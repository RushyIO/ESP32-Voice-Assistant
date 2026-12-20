#include "hw_tests.h"
#include "config.h"

#include <Wire.h>

void runOledHardwareTest(OledUI& oled) {
  Serial.println("\n=== PHASE 1a: OLED Hardware Test (SSD1306 0x3C) ===");
  bool oledOk = oled.begin();
  Serial.printf("OLED init: %s\n", oledOk ? "OK" : "FAILED");

  Serial.println("Scanning I2C bus (SDA=21, SCL=22)...");
  bool foundOled = false;
  for (uint8_t addr = 1; addr < 127; addr++) {
    Wire.beginTransmission(addr);
    if (Wire.endTransmission() == 0) {
      Serial.printf("  Found I2C device at 0x%02X\n", addr);
      if (addr == OLED_I2C_ADDR) foundOled = true;
    }
  }

  uint32_t frame = 0;
  for (;;) {
    oled.showTestFrame(frame++, foundOled);
    delay(150);
  }
}

void runSpeakerHardwareTest(AudioOutput& audioOut, OledUI& oled) {
  Serial.println("\n=== PHASE 1b: MAX98357A I2S Speaker Test ===");
  bool oledOk = oled.begin();
  if (oledOk) {
    oled.showBoot("SPEAKER TEST", "MAX98357A I2S");
  }

  if (!audioOut.begin()) {
    Serial.println("ERROR: I2S driver install failed!");
    if (oledOk) oled.showResultError("I2S init failed");
    for (;;) delay(1000);
  }

  Serial.printf("I2S initialized (BCLK=%d, LRC=%d, DIN=%d, Vol=%.2f)\n",
                PIN_I2S_BCLK, PIN_I2S_LRC, PIN_I2S_DIN, SPEAKER_VOLUME_SCALE);

  for (;;) {
    Serial.println("Playing startup chime (C5-E5-G5)...");
    if (oledOk) oled.showBoot("SPEAKER TEST", "Startup Chime");
    audioOut.playStartupChime();
    delay(1500);

    Serial.println("Playing reminder alert...");
    if (oledOk) oled.showBoot("SPEAKER TEST", "Reminder Alert");
    audioOut.playReminderAlert();
    delay(2000);

    Serial.println("Playing 440 Hz reference tone (400 ms)...");
    if (oledOk) oled.showBoot("SPEAKER TEST", "440 Hz Tone");
    audioOut.playTone(440.0f, 400);
    delay(2000);
  }
}

void runMicHardwareTest(AudioInput& audioIn, OledUI& oled) {
  Serial.println("\n=== PHASE 1c: MAX4466 16kHz ADC & DC Calibration Test ===");
  bool oledOk = oled.begin();
  if (oledOk) {
    oled.showBoot("MIC TEST", "Calibrating ADC...");
  }

  if (!audioIn.begin()) {
    Serial.println("ERROR: AudioInput init failed!");
    if (oledOk) oled.showResultError("ADC init failed");
    for (;;) delay(1000);
  }

  Serial.printf("Calibrated DC midpoint: %ld (expected ~1800-2100 on 12-bit ADC)\n",
                (long)audioIn.getDcOffset());

  for (;;) {
    uint16_t minRaw = 0, maxRaw = 0;
    float avgRaw = 0.0f, actualHz = 0.0f;

    audioIn.runAdcDiagnosticWindow(500, minRaw, maxRaw, avgRaw, actualHz);
    uint8_t level = audioIn.getLevelPercent();

    Serial.printf("SampleRate=%.1f Hz | DC_Calib=%ld | RawMin=%u Max=%u Avg=%.1f P2P=%u | Level=%u%%\n",
                  actualHz,
                  (long)audioIn.getDcOffset(),
                  minRaw, maxRaw, avgRaw,
                  (unsigned)(maxRaw - minRaw),
                  (unsigned)level);

    if (oledOk) {
      oled.showListening(0.5f, 0.5f, level);
    }
    delay(200);
  }
}
