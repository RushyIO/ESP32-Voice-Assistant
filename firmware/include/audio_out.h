#pragma once

#include <Arduino.h>

class AudioInput;

class AudioOutput {
public:
  bool begin();

  void playTone(float freqHz, uint16_t durationMs, float volumeScale = -1.0f);
  void playSilence(uint16_t durationMs);

  // Plays 8 kHz G.711 u-law TTS audio stored in AudioInput, upsampled 2x to 16 kHz I2S
  void playUlaw8k(const AudioInput& ttsStore, float volumeScale = -1.0f);

  void playStartupChime();
  void playListenStartCue();
  void playListenStopCue();
  void playSuccessChime();
  void playErrorCue();
  void playReminderAlert();

private:
  bool _initialized = false;
};
