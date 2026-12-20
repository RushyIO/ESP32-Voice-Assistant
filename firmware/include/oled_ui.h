#pragma once

#include <Arduino.h>

class OledUI {
public:
  bool begin();

  void showBoot(const char* line1, const char* line2 = nullptr);
  void showIdle(const char* timeStr, const char* dateStr, int rssi,
                const char* nextTitle, const char* nextTime);
  void showListening(float elapsedSec, float maxSec, uint8_t levelPct);
  void showProcessing(uint8_t step, const char* stageMsg);
  void showResultOk(const char* intent, const char* title, const char* displayTime);
  void showResultError(const char* errMsg);
  void showAlert(const char* title, const char* timeStr, bool invertHeader,
                 const char* footerHint = "Say 'OK' or press BTN");
  void showAlertListening(const char* title, const char* timeStr, uint8_t levelPct);

  // Animated Bluetooth Spotify Music Player UI
  void showMusicPlayer(bool connected, bool playing, const char* title, const char* artist,
                       const uint8_t eqBars[8], const uint8_t eqPeaks[8], uint32_t animFrame);

  // Phase 1a verification helper
  void showTestFrame(uint32_t frameCounter, bool i2cOk);

private:
  bool _ready = false;
  void drawHeaderBar(const char* leftText, const char* rightText, bool inverted = false);
  void drawWrappedText(int16_t x, int16_t y, const char* text, uint8_t maxLines);
  void drawScrollingLine(int16_t x, int16_t y, uint8_t maxChars, const char* text, uint32_t tick);
  const char* formatIntentBadge(const char* intent);
};
