#pragma once

#include <Arduino.h>

class AudioInput {
public:
  bool begin();
  void calibrateDcOffset();

  // ackMode=false: uses chunks 0..7 (4.0s).
  // ackMode=true:  uses chunks 3..7 (2.5s), preserving cached TTS in chunks 0..2.
  bool startRecording(bool ackMode = false);
  void stopRecording();

  bool isRecording() const { return _recording; }
  bool isBufferFull() const;

  uint8_t readWavByte(size_t offset) const;
  size_t getWavSizeBytes() const;
  uint32_t getSampleCount() const;
  uint32_t getRecordedMs() const;

  // Live microphone activity (0..100%) for OLED VU meter
  uint8_t getLevelPercent();
  int32_t getDcOffset() const { return _dcOffset; }

  // Local voice-activity check for the current/last recording
  bool hasVoiceActivity(uint32_t& outVoiceSamples, int32_t& outPeak) const;

  // Cached TTS u-law storage in chunks 0..2 (up to 24,000 bytes = 3.0s @ 8kHz)
  void writeTtsByte(size_t offset, uint8_t val);
  uint8_t readTtsByte(size_t offset) const;
  void setTtsLength(size_t len);
  size_t getTtsLength() const { return _ttsLen; }

  // Phase 1c diagnostic helper
  void runAdcDiagnosticWindow(uint32_t windowMs, uint16_t& outMin, uint16_t& outMax,
                              float& outAvg, float& outActualHz);

private:
  volatile bool _recording = false;
  int32_t _dcOffset = 2048;
  bool _initialized = false;
  size_t _ttsLen = 0;

  void writeWavHeader(uint32_t sampleCount);
};
