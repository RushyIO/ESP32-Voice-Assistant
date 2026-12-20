#include "audio_out.h"
#include "audio_in.h"
#include "config.h"

#include <driver/i2s.h>
#include <math.h>

static constexpr i2s_port_t kI2sPort = I2S_NUM_0;
static constexpr float kTwoPi = 6.283185307f;

static inline int16_t ulawToPcm16(uint8_t u) {
  u = (uint8_t)(~u);
  int32_t sign = (u & 0x80);
  int32_t exp = (u >> 4) & 0x07;
  int32_t mantissa = u & 0x0F;
  int32_t sample = ((mantissa << 3) + 132) << exp;
  sample -= 132;
  return (int16_t)(sign ? -sample : sample);
}

bool AudioOutput::begin() {
  if (_initialized) return true;

  i2s_config_t cfg = {};
  cfg.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX);
  cfg.sample_rate = AUDIO_OUT_SAMPLE_RATE;
  cfg.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
  cfg.channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT;
  cfg.communication_format = I2S_COMM_FORMAT_STAND_I2S;
  cfg.intr_alloc_flags = ESP_INTR_FLAG_LEVEL1;
  cfg.dma_buf_count = 4;
  cfg.dma_buf_len = 256;
  cfg.use_apll = false;
  cfg.tx_desc_auto_clear = true;
  cfg.fixed_mclk = 0;

  if (i2s_driver_install(kI2sPort, &cfg, 0, nullptr) != ESP_OK) {
    return false;
  }

  i2s_pin_config_t pins = {};
  pins.bck_io_num = PIN_I2S_BCLK;
  pins.ws_io_num = PIN_I2S_LRC;
  pins.data_out_num = PIN_I2S_DIN;
  pins.data_in_num = I2S_PIN_NO_CHANGE;

  if (i2s_set_pin(kI2sPort, &pins) != ESP_OK) {
    i2s_driver_uninstall(kI2sPort);
    return false;
  }

  i2s_zero_dma_buffer(kI2sPort);
  _initialized = true;
  return true;
}

void AudioOutput::playTone(float freqHz, uint16_t durationMs, float volumeScale) {
  if (!_initialized || durationMs == 0) return;

  float vol = (volumeScale < 0.0f) ? SPEAKER_VOLUME_SCALE : volumeScale;
  if (vol > 0.8f) vol = 0.8f;

  const uint32_t totalFrames = ((uint32_t)AUDIO_OUT_SAMPLE_RATE * durationMs) / 1000UL;
  const uint32_t attackFrames = AUDIO_OUT_SAMPLE_RATE / 100;
  const uint32_t releaseFrames = AUDIO_OUT_SAMPLE_RATE / 40;

  int16_t stereoChunk[128 * 2];
  float phase = 0.0f;
  const float phaseStep = kTwoPi * freqHz / (float)AUDIO_OUT_SAMPLE_RATE;

  uint32_t framesDone = 0;
  while (framesDone < totalFrames) {
    uint32_t n = totalFrames - framesDone;
    if (n > 128) n = 128;

    for (uint32_t i = 0; i < n; i++) {
      uint32_t idx = framesDone + i;
      float env = 1.0f;
      if (idx < attackFrames) {
        env = (float)idx / (float)attackFrames;
      } else if (idx + releaseFrames > totalFrames) {
        env = (float)(totalFrames - idx) / (float)releaseFrames;
      }

      int16_t s = (int16_t)(sinf(phase) * env * vol * 32767.0f);
      stereoChunk[i * 2]     = s;
      stereoChunk[i * 2 + 1] = s;

      phase += phaseStep;
      if (phase >= kTwoPi) phase -= kTwoPi;
    }

    size_t written = 0;
    i2s_write(kI2sPort, stereoChunk, n * sizeof(int16_t) * 2, &written, portMAX_DELAY);
    framesDone += n;
  }

  i2s_zero_dma_buffer(kI2sPort);
}

void AudioOutput::playSilence(uint16_t durationMs) {
  if (!_initialized || durationMs == 0) return;
  int16_t zeros[128 * 2] = {0};
  uint32_t totalFrames = ((uint32_t)AUDIO_OUT_SAMPLE_RATE * durationMs) / 1000UL;
  uint32_t done = 0;
  while (done < totalFrames) {
    uint32_t n = totalFrames - done;
    if (n > 128) n = 128;
    size_t written = 0;
    i2s_write(kI2sPort, zeros, n * sizeof(int16_t) * 2, &written, portMAX_DELAY);
    done += n;
  }
}

void AudioOutput::playUlaw8k(const AudioInput& ttsStore, float volumeScale) {
  size_t totalBytes = ttsStore.getTtsLength();
  if (!_initialized || totalBytes == 0) return;

  float vol = (volumeScale < 0.0f) ? SPEAKER_VOICE_SCALE : volumeScale;
  if (vol > 0.9f) vol = 0.9f;

  // Upsample 8 kHz -> 16 kHz (2 output frames per input byte) via linear interpolation
  int16_t stereoChunk[128 * 2]; // 64 input samples -> 128 stereo output frames
  int32_t prevSample = 0;
  size_t pos = 0;

  while (pos < totalBytes) {
    size_t inCount = totalBytes - pos;
    if (inCount > 64) inCount = 64;

    for (size_t i = 0; i < inCount; i++) {
      int32_t raw = (int32_t)ulawToPcm16(ttsStore.readTtsByte(pos + i));
      int32_t scaled = (int32_t)((float)raw * vol);
      if (scaled > 32767) scaled = 32767;
      if (scaled < -32768) scaled = -32768;

      int16_t mid = (int16_t)((prevSample + scaled) / 2);
      int16_t cur = (int16_t)scaled;

      size_t outIdx = i * 4;
      stereoChunk[outIdx]     = mid;
      stereoChunk[outIdx + 1] = mid;
      stereoChunk[outIdx + 2] = cur;
      stereoChunk[outIdx + 3] = cur;

      prevSample = scaled;
    }

    size_t written = 0;
    i2s_write(kI2sPort, stereoChunk, inCount * 2 * sizeof(int16_t) * 2, &written, portMAX_DELAY);
    pos += inCount;
  }

  i2s_zero_dma_buffer(kI2sPort);
}

void AudioOutput::playStartupChime() {
  playTone(523.25f, 90);
  playTone(659.25f, 90);
  playTone(783.99f, 150);
}

void AudioOutput::playListenStartCue() {
  playTone(880.0f, 100, 0.45f);
}

void AudioOutput::playListenStopCue() {
  playTone(659.25f, 90, 0.40f);
}

void AudioOutput::playSuccessChime() {
  playTone(783.99f, 90);
  playTone(1046.50f, 180);
}

void AudioOutput::playErrorCue() {
  playTone(329.63f, 120);
  playSilence(40);
  playTone(261.63f, 180);
}

void AudioOutput::playReminderAlert() {
  for (int rep = 0; rep < 2; rep++) {
    playTone(880.00f, 110);
    playTone(1174.66f, 110);
    playTone(1318.51f, 200);
    if (rep == 0) playSilence(160);
  }
}
