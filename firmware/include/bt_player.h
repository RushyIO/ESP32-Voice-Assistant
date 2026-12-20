#pragma once

#include <Arduino.h>

class OledUI;

class BtPlayer {
public:
  bool begin();
  void stop();

  void updateDisplay(OledUI& oled);
  void togglePlayPause();
  void nextTrack();

  bool isConnected() const;
  bool isPlaying() const;
};
