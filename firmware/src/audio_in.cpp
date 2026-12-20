#include "audio_in.h"
#include "config.h"

#include <driver/adc.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <string.h>

// 8 x 8,000B chunks (64 KB total) allocated once at boot.
// Normal PTT uses chunks 0..7 (4.0s). Alert mode keeps TTS in chunks 0..2 and
// captures "OK" replies in chunks 3..7 (up to 2.5s) with zero extra DRAM.
static uint8_t  s_wavHeader[WAV_HEADER_SIZE] = {0};
static uint8_t* s_pcmChunks[AUDIO_CHUNK_COUNT] = {nullptr};

static hw_timer_t* s_adcTimer = nullptr;
static TaskHandle_t s_adcTaskHandle = nullptr;
static volatile bool s_isrActive = false;
static volatile uint32_t s_sampleIdx = 0;
static volatile uint32_t s_maxRecSamples = AUDIO_MAX_SAMPLES;
static volatile uint8_t  s_chunkOffset = 0;
static volatile int32_t  s_dcMidpoint = 2048;
static volatile int32_t  s_peakAbs = 0;
static volatile int32_t  s_sessionPeakAbs = 0;
static volatile uint32_t s_voiceSamples = 0;

// 1-pole DC blocker state
static float s_hpPrevX = 0.0f;
static float s_hpPrevY = 0.0f;

static void IRAM_ATTR onAdcTimerISR() {
  if (!s_isrActive || s_adcTaskHandle == nullptr) {
    return;
  }
  BaseType_t woken = pdFALSE;
  vTaskNotifyGiveFromISR(s_adcTaskHandle, &woken);
  if (woken == pdTRUE) {
    portYIELD_FROM_ISR();
  }
}

static void adcSamplingTask(void* param) {
  (void)param;
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    if (!s_isrActive) {
      continue;
    }

    uint32_t idx = s_sampleIdx;
    if (idx >= s_maxRecSamples) {
      s_isrActive = false;
      continue;
    }

    int raw = adc1_get_raw(MIC_ADC1_CHANNEL);
    int32_t centered = (int32_t)raw - s_dcMidpoint;

    // 1-pole high-pass DC blocker
    float x = (float)centered;
    float y = x - s_hpPrevX + 0.995f * s_hpPrevY;
    s_hpPrevX = x;
    s_hpPrevY = y;

    int32_t filtered = (int32_t)y;
    if (abs(filtered) < MIC_NOISE_GATE_DELTA) {
      filtered = 0;
    }

    int32_t scaled = filtered * MIC_SOFTWARE_GAIN;
    if (scaled > 32767) scaled = 32767;
    if (scaled < -32768) scaled = -32768;

    int32_t absVal = abs(scaled);
    if (absVal > s_peakAbs) s_peakAbs = absVal;
    if (absVal > s_sessionPeakAbs) s_sessionPeakAbs = absVal;
    if (absVal >= ACK_VAD_SAMPLE_THRESH) {
      s_voiceSamples = s_voiceSamples + 1;
    }

    uint32_t chunkIdx = (uint32_t)s_chunkOffset + (idx / AUDIO_SAMPLES_PER_CHUNK);
    uint32_t byteInChunk = (idx % AUDIO_SAMPLES_PER_CHUNK) * 2;
    int16_t sample = (int16_t)scaled;
    s_pcmChunks[chunkIdx][byteInChunk]     = (uint8_t)(sample & 0xFF);
    s_pcmChunks[chunkIdx][byteInChunk + 1] = (uint8_t)((sample >> 8) & 0xFF);

    s_sampleIdx = idx + 1;
    if (s_sampleIdx >= s_maxRecSamples) {
      s_isrActive = false;
    }
  }
}

bool AudioInput::begin() {
  if (_initialized) return true;

  for (uint8_t i = 0; i < AUDIO_CHUNK_COUNT; i++) {
    if (s_pcmChunks[i] == nullptr) {
      s_pcmChunks[i] = (uint8_t*)heap_caps_malloc(AUDIO_BYTES_PER_CHUNK, MALLOC_CAP_8BIT);
      if (s_pcmChunks[i] == nullptr) {
        Serial.printf("[AudioIn] Chunk %u alloc failed (free=%lu, maxBlock=%lu)\n",
                      (unsigned)i,
                      (unsigned long)ESP.getFreeHeap(),
                      (unsigned long)ESP.getMaxAllocHeap());
        return false;
      }
    }
  }

  Serial.printf("[AudioIn] Allocated %u x %uB PCM chunks (free=%lu, maxBlock=%lu)\n",
                (unsigned)AUDIO_CHUNK_COUNT,
                (unsigned)AUDIO_BYTES_PER_CHUNK,
                (unsigned long)ESP.getFreeHeap(),
                (unsigned long)ESP.getMaxAllocHeap());

  adc1_config_width(ADC_WIDTH_BIT_12);
  adc1_config_channel_atten(MIC_ADC1_CHANNEL, ADC_ATTEN_DB_12);

  BaseType_t ok = xTaskCreatePinnedToCore(
    adcSamplingTask,
    "adc_8k",
    2048,
    nullptr,
    configMAX_PRIORITIES - 2,
    &s_adcTaskHandle,
    1
  );
  if (ok != pdPASS || s_adcTaskHandle == nullptr) {
    return false;
  }

  const uint32_t alarmTicks = 2000000UL / AUDIO_IN_SAMPLE_RATE;
#if ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 0, 0)
  s_adcTimer = timerBegin(2000000);
  if (!s_adcTimer) return false;
  timerAttachInterrupt(s_adcTimer, &onAdcTimerISR);
  timerAlarm(s_adcTimer, alarmTicks, true, 0);
  timerStop(s_adcTimer);
#else
  s_adcTimer = timerBegin(0, 40, true); // 80 MHz / 40 = 2 MHz
  if (!s_adcTimer) return false;
  timerAttachInterrupt(s_adcTimer, &onAdcTimerISR, true);
  timerAlarmWrite(s_adcTimer, alarmTicks, true);
#endif

  _initialized = true;
  calibrateDcOffset();
  return true;
}

void AudioInput::calibrateDcOffset() {
  int64_t sum = 0;
  for (uint16_t i = 0; i < MIC_CALIB_SAMPLES; i++) {
    sum += adc1_get_raw(MIC_ADC1_CHANNEL);
    delayMicroseconds(200);
  }
  _dcOffset = (int32_t)(sum / MIC_CALIB_SAMPLES);
  s_dcMidpoint = _dcOffset;
}

bool AudioInput::startRecording(bool ackMode) {
  if (!_initialized || _recording) return false;

  s_chunkOffset = ackMode ? AUDIO_TTS_CHUNKS : 0;
  s_maxRecSamples = ackMode
    ? ((AUDIO_CHUNK_COUNT - AUDIO_TTS_CHUNKS) * AUDIO_SAMPLES_PER_CHUNK)
    : AUDIO_MAX_SAMPLES;

  s_sampleIdx = 0;
  s_peakAbs = 0;
  s_sessionPeakAbs = 0;
  s_voiceSamples = 0;
  s_hpPrevX = 0.0f;
  s_hpPrevY = 0.0f;
  s_dcMidpoint = _dcOffset;

  _recording = true;
  s_isrActive = true;

#if ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 0, 0)
  timerRestart(s_adcTimer);
  timerStart(s_adcTimer);
#else
  timerWrite(s_adcTimer, 0);
  timerAlarmEnable(s_adcTimer);
#endif
  return true;
}

void AudioInput::stopRecording() {
  if (!_recording) return;

  s_isrActive = false;
#if ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 0, 0)
  timerStop(s_adcTimer);
#else
  timerAlarmDisable(s_adcTimer);
#endif
  _recording = false;

  delay(2);
  writeWavHeader(s_sampleIdx);
}

bool AudioInput::isBufferFull() const {
  return s_sampleIdx >= s_maxRecSamples;
}

uint8_t AudioInput::readWavByte(size_t offset) const {
  if (offset < WAV_HEADER_SIZE) {
    return s_wavHeader[offset];
  }
  size_t pcmOffset = offset - WAV_HEADER_SIZE;
  size_t chunkIdx = (size_t)s_chunkOffset + (pcmOffset / AUDIO_BYTES_PER_CHUNK);
  if (chunkIdx >= AUDIO_CHUNK_COUNT || s_pcmChunks[chunkIdx] == nullptr) {
    return 0;
  }
  return s_pcmChunks[chunkIdx][pcmOffset % AUDIO_BYTES_PER_CHUNK];
}

size_t AudioInput::getWavSizeBytes() const {
  return WAV_HEADER_SIZE + (s_sampleIdx * 2);
}

uint32_t AudioInput::getSampleCount() const {
  return s_sampleIdx;
}

uint32_t AudioInput::getRecordedMs() const {
  return (uint32_t)((s_sampleIdx * 1000ULL) / AUDIO_IN_SAMPLE_RATE);
}

uint8_t AudioInput::getLevelPercent() {
  int32_t peak = s_peakAbs;
  s_peakAbs = 0;
  int32_t pct = (peak * 100) / 24000;
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  return (uint8_t)pct;
}

bool AudioInput::hasVoiceActivity(uint32_t& outVoiceSamples, int32_t& outPeak) const {
  outVoiceSamples = s_voiceSamples;
  outPeak = s_sessionPeakAbs;
  return (s_voiceSamples >= ACK_VAD_MIN_SAMPLES) && (s_sessionPeakAbs >= (ACK_VAD_SAMPLE_THRESH + 800));
}

void AudioInput::writeTtsByte(size_t offset, uint8_t val) {
  if (offset >= AUDIO_TTS_MAX_BYTES) return;
  size_t chunkIdx = offset / AUDIO_BYTES_PER_CHUNK;
  if (s_pcmChunks[chunkIdx] != nullptr) {
    s_pcmChunks[chunkIdx][offset % AUDIO_BYTES_PER_CHUNK] = val;
  }
}

uint8_t AudioInput::readTtsByte(size_t offset) const {
  if (offset >= _ttsLen || offset >= AUDIO_TTS_MAX_BYTES) return 0xFF; // u-law silence
  size_t chunkIdx = offset / AUDIO_BYTES_PER_CHUNK;
  if (s_pcmChunks[chunkIdx] == nullptr) return 0xFF;
  return s_pcmChunks[chunkIdx][offset % AUDIO_BYTES_PER_CHUNK];
}

void AudioInput::setTtsLength(size_t len) {
  _ttsLen = (len > AUDIO_TTS_MAX_BYTES) ? AUDIO_TTS_MAX_BYTES : len;
}

void AudioInput::writeWavHeader(uint32_t sampleCount) {
  uint32_t dataSize = sampleCount * (AUDIO_BITS_PER_SAMPLE / 8) * AUDIO_CHANNELS;
  uint32_t riffSize = 36 + dataSize;
  uint32_t sampleRate = AUDIO_IN_SAMPLE_RATE;
  uint32_t byteRate = AUDIO_IN_SAMPLE_RATE * AUDIO_CHANNELS * (AUDIO_BITS_PER_SAMPLE / 8);
  uint16_t blockAlign = AUDIO_CHANNELS * (AUDIO_BITS_PER_SAMPLE / 8);
  uint16_t bitsPerSample = AUDIO_BITS_PER_SAMPLE;
  uint16_t channels = AUDIO_CHANNELS;

  uint8_t* h = s_wavHeader;
  memcpy(h + 0,  "RIFF", 4);
  memcpy(h + 4,  &riffSize, 4);
  memcpy(h + 8,  "WAVE", 4);
  memcpy(h + 12, "fmt ", 4);
  uint32_t fmtSize = 16;
  uint16_t audioFmt = 1;
  memcpy(h + 16, &fmtSize, 4);
  memcpy(h + 20, &audioFmt, 2);
  memcpy(h + 22, &channels, 2);
  memcpy(h + 24, &sampleRate, 4);
  memcpy(h + 28, &byteRate, 4);
  memcpy(h + 32, &blockAlign, 2);
  memcpy(h + 34, &bitsPerSample, 2);
  memcpy(h + 36, "data", 4);
  memcpy(h + 40, &dataSize, 4);
}

void AudioInput::runAdcDiagnosticWindow(uint32_t windowMs, uint16_t& outMin, uint16_t& outMax,
                                        float& outAvg, float& outActualHz) {
  calibrateDcOffset();
  uint32_t startUs = micros();
  startRecording(false);
  delay(windowMs);
  stopRecording();
  uint32_t elapsedUs = micros() - startUs;

  uint32_t count = getSampleCount();
  outActualHz = (elapsedUs > 0) ? ((float)count * 1000000.0f / (float)elapsedUs) : 0.0f;

  uint16_t minV = 4095, maxV = 0;
  uint64_t sum = 0;
  const uint16_t probeN = 500;
  for (uint16_t i = 0; i < probeN; i++) {
    uint16_t v = (uint16_t)adc1_get_raw(MIC_ADC1_CHANNEL);
    if (v < minV) minV = v;
    if (v > maxV) maxV = v;
    sum += v;
    delayMicroseconds(100);
  }
  outMin = minV;
  outMax = maxV;
  outAvg = (float)sum / (float)probeN;
}
