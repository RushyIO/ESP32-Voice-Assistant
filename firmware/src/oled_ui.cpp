#include "oled_ui.h"
#include "config.h"

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <math.h>
#include <string.h>

static Adafruit_SSD1306 s_display(OLED_WIDTH, OLED_HEIGHT, &Wire, -1);

bool OledUI::begin() {
  Wire.begin(PIN_OLED_SDA, PIN_OLED_SCL);
  Wire.setClock(400000);

  if (!s_display.begin(SSD1306_SWITCHCAPVCC, OLED_I2C_ADDR)) {
    _ready = false;
    return false;
  }

  _ready = true;
  s_display.clearDisplay();
  s_display.setTextColor(SSD1306_WHITE);
  s_display.setTextWrap(false);
  s_display.display();
  return true;
}

void OledUI::drawHeaderBar(const char* leftText, const char* rightText, bool inverted) {
  if (inverted) {
    s_display.fillRect(0, 0, OLED_WIDTH, 12, SSD1306_WHITE);
    s_display.setTextColor(SSD1306_BLACK);
  } else {
    s_display.drawFastHLine(0, 11, OLED_WIDTH, SSD1306_WHITE);
    s_display.setTextColor(SSD1306_WHITE);
  }

  s_display.setTextSize(1);
  s_display.setCursor(2, 2);
  if (leftText) s_display.print(leftText);

  if (rightText) {
    int16_t x1, y1;
    uint16_t w, h;
    s_display.getTextBounds(rightText, 0, 0, &x1, &y1, &w, &h);
    s_display.setCursor(OLED_WIDTH - w - 2, 2);
    s_display.print(rightText);
  }

  s_display.setTextColor(SSD1306_WHITE);
}

void OledUI::drawWrappedText(int16_t x, int16_t y, const char* text, uint8_t maxLines) {
  if (!text || !*text) return;

  const uint8_t charsPerLine = 20; // 6px font * 20 = 120px
  char lineBuf[24];
  const char* p = text;
  uint8_t line = 0;

  while (*p && line < maxLines) {
    size_t len = strlen(p);
    if (len <= charsPerLine) {
      s_display.setCursor(x, y + line * 10);
      s_display.print(p);
      break;
    }

    // Find a clean space break
    size_t cut = charsPerLine;
    while (cut > 0 && p[cut] != ' ') {
      cut--;
    }
    if (cut == 0) cut = charsPerLine;

    size_t copyLen = (cut < sizeof(lineBuf) - 1) ? cut : (sizeof(lineBuf) - 1);
    memcpy(lineBuf, p, copyLen);
    lineBuf[copyLen] = '\0';

    // Append ellipsis if truncating on the last allowed line
    if (line == maxLines - 1 && strlen(p) > copyLen) {
      if (copyLen >= 3) {
        lineBuf[copyLen - 3] = '.';
        lineBuf[copyLen - 2] = '.';
        lineBuf[copyLen - 1] = '.';
      }
    }

    s_display.setCursor(x, y + line * 10);
    s_display.print(lineBuf);

    p += cut;
    while (*p == ' ') p++;
    line++;
  }
}

const char* OledUI::formatIntentBadge(const char* intent) {
  if (!intent) return "EVENT";
  if (strcmp(intent, "schedule_meeting") == 0) return "MEETING";
  if (strcmp(intent, "save_date") == 0) return "DATE";
  if (strcmp(intent, "set_reminder") == 0) return "REMINDER";
  return "SAVED";
}

void OledUI::showBoot(const char* line1, const char* line2) {
  if (!_ready) return;
  s_display.clearDisplay();
  drawHeaderBar("VOICE ASSISTANT", "ESP32");

  s_display.setTextSize(1);
  s_display.setCursor(0, 22);
  if (line1) s_display.print(line1);

  if (line2) {
    s_display.setCursor(0, 36);
    s_display.print(line2);
  }
  s_display.display();
}

void OledUI::showIdle(const char* timeStr, const char* dateStr, int rssi,
                      const char* nextTitle, const char* nextTime) {
  if (!_ready) return;
  s_display.clearDisplay();

  char rssiBuf[12];
  if (rssi == 0) {
    snprintf(rssiBuf, sizeof(rssiBuf), "NO WIFI");
  } else {
    snprintf(rssiBuf, sizeof(rssiBuf), "%ddBm", rssi);
  }
  drawHeaderBar(dateStr ? dateStr : "READY", rssiBuf);

  // Big centered clock
  s_display.setTextSize(2);
  s_display.setCursor(16, 16);
  s_display.print(timeStr ? timeStr : "--:--");

  // Divider + next upcoming schedule or PTT prompt
  s_display.drawFastHLine(0, 38, OLED_WIDTH, SSD1306_WHITE);
  s_display.setTextSize(1);
  if (nextTitle && nextTitle[0] != '\0') {
    char buf[22];
    snprintf(buf, sizeof(buf), "Next: %.15s", nextTitle);
    s_display.setCursor(0, 42);
    s_display.print(buf);
    s_display.setCursor(0, 54);
    s_display.print(nextTime ? nextTime : "");
  } else {
    s_display.setCursor(4, 44);
    s_display.print("No upcoming events");
    s_display.setCursor(4, 55);
    s_display.print("Hold BTN to speak");
  }
  s_display.display();
}

void OledUI::showListening(float elapsedSec, float maxSec, uint8_t levelPct) {
  if (!_ready) return;
  s_display.clearDisplay();

  char secBuf[16];
  snprintf(secBuf, sizeof(secBuf), "%.1f/%.0fs", elapsedSec, maxSec);
  drawHeaderBar("LISTENING...", secBuf, true);

  // Microphone level meter bar
  s_display.setTextSize(1);
  s_display.setCursor(0, 18);
  s_display.print("Speak command now");

  s_display.drawRect(0, 31, OLED_WIDTH, 12, SSD1306_WHITE);
  uint16_t barW = (uint16_t)((levelPct / 100.0f) * (OLED_WIDTH - 4));
  if (barW > OLED_WIDTH - 4) barW = OLED_WIDTH - 4;
  if (barW > 0) {
    s_display.fillRect(2, 33, barW, 8, SSD1306_WHITE);
  }

  // Time progress bar at bottom
  float ratio = (maxSec > 0.0f) ? (elapsedSec / maxSec) : 0.0f;
  if (ratio > 1.0f) ratio = 1.0f;
  s_display.drawRect(0, 50, OLED_WIDTH, 8, SSD1306_WHITE);
  uint16_t timeW = (uint16_t)(ratio * (OLED_WIDTH - 4));
  if (timeW > 0) {
    s_display.fillRect(2, 52, timeW, 4, SSD1306_WHITE);
  }
  s_display.display();
}

void OledUI::showProcessing(uint8_t step, const char* stageMsg) {
  if (!_ready) return;
  s_display.clearDisplay();
  drawHeaderBar("PROCESSING", "CLOUD");

  s_display.setTextSize(1);
  s_display.setCursor(0, 22);
  s_display.print(stageMsg ? stageMsg : "Analyzing voice...");

  // Animated 4-dot spinner
  for (uint8_t i = 0; i < 4; i++) {
    int16_t cx = 36 + i * 18;
    if ((step % 4) == i) {
      s_display.fillCircle(cx, 44, 4, SSD1306_WHITE);
    } else {
      s_display.drawCircle(cx, 44, 4, SSD1306_WHITE);
    }
  }
  s_display.display();
}

void OledUI::showResultOk(const char* intent, const char* title, const char* displayTime) {
  if (!_ready) return;
  s_display.clearDisplay();
  drawHeaderBar("SAVED", formatIntentBadge(intent), true);

  s_display.setTextSize(1);
  drawWrappedText(0, 18, title ? title : "Calendar Event", 2);

  s_display.drawFastHLine(0, 44, OLED_WIDTH, SSD1306_WHITE);
  s_display.setCursor(0, 50);
  s_display.print(displayTime ? displayTime : "");
  s_display.display();
}

void OledUI::showResultError(const char* errMsg) {
  if (!_ready) return;
  s_display.clearDisplay();
  drawHeaderBar("ERROR", "RETRY", true);

  s_display.setTextSize(1);
  drawWrappedText(0, 20, errMsg ? errMsg : "Request failed", 3);
  s_display.display();
}

void OledUI::showAlert(const char* title, const char* timeStr, bool invertHeader,
                       const char* footerHint) {
  if (!_ready) return;
  s_display.clearDisplay();
  drawHeaderBar("!! REMINDER !!", timeStr ? timeStr : "NOW", invertHeader);

  s_display.setTextSize(1);
  drawWrappedText(0, 18, title ? title : "Scheduled Alert", 2);

  s_display.drawFastHLine(0, 46, OLED_WIDTH, SSD1306_WHITE);
  s_display.setCursor(2, 52);
  s_display.print(footerHint ? footerHint : "Say 'OK' or press BTN");
  s_display.display();
}

void OledUI::showAlertListening(const char* title, const char* timeStr, uint8_t levelPct) {
  if (!_ready) return;
  s_display.clearDisplay();
  drawHeaderBar("SAY 'OK' NOW", timeStr ? timeStr : "NOW", true);

  s_display.setTextSize(1);
  drawWrappedText(0, 16, title ? title : "Reminder", 2);

  // Live mic VU bar so user sees the mic picking up "OK"
  s_display.drawRect(0, 40, OLED_WIDTH, 10, SSD1306_WHITE);
  uint16_t barW = (uint16_t)((levelPct / 100.0f) * (OLED_WIDTH - 4));
  if (barW > OLED_WIDTH - 4) barW = OLED_WIDTH - 4;
  if (barW > 0) {
    s_display.fillRect(2, 42, barW, 6, SSD1306_WHITE);
  }
  s_display.setCursor(2, 54);
  s_display.print("Speak 'OK' | BTN=stop");
  s_display.display();
}

void OledUI::drawScrollingLine(int16_t x, int16_t y, uint8_t maxChars, const char* text, uint32_t tick) {
  if (!text || !*text) return;
  size_t len = strlen(text);
  char buf[32];
  if (maxChars >= sizeof(buf)) maxChars = sizeof(buf) - 1;

  if (len <= maxChars) {
    s_display.setCursor(x, y);
    s_display.print(text);
    return;
  }

  // Smooth marquee scroll with brief pause at start
  size_t cycle = len + 4;
  size_t offset = (tick / 2) % cycle;
  for (uint8_t i = 0; i < maxChars; i++) {
    size_t idx = (offset + i) % cycle;
    buf[i] = (idx < len) ? text[idx] : ' ';
  }
  buf[maxChars] = '\0';
  s_display.setCursor(x, y);
  s_display.print(buf);
}

void OledUI::showMusicPlayer(bool connected, bool playing, const char* title, const char* artist,
                             const uint8_t eqBars[8], const uint8_t eqPeaks[8], uint32_t animFrame) {
  if (!_ready) return;
  s_display.clearDisplay();

  const char* statusLeft = connected ? (playing ? "BT PLAYING" : "BT PAUSED") : "BT PAIRING";
  drawHeaderBar(statusLeft, "SPOTIFY", connected && playing);

  // Spinning vinyl disc icon on the left
  const int16_t cx = 12;
  const int16_t cy = 26;
  s_display.drawCircle(cx, cy, 10, SSD1306_WHITE);
  s_display.drawCircle(cx, cy, 3, SSD1306_WHITE);
  s_display.drawPixel(cx, cy, SSD1306_WHITE);

  float angle = (connected && playing) ? ((float)animFrame * 0.45f) : 0.4f;
  int16_t sx = cx + (int16_t)(cosf(angle) * 6.5f);
  int16_t sy = cy + (int16_t)(sinf(angle) * 6.5f);
  int16_t ox = cx - (int16_t)(cosf(angle) * 6.5f);
  int16_t oy = cy - (int16_t)(sinf(angle) * 6.5f);
  s_display.fillCircle(sx, sy, 1, SSD1306_WHITE);
  s_display.fillCircle(ox, oy, 1, SSD1306_WHITE);

  // Track title and artist on the right (16 chars @ 6px = 96px)
  s_display.setTextSize(1);
  if (connected) {
    const char* t = (title && title[0]) ? title : "Bluetooth Connected";
    const char* a = (artist && artist[0]) ? artist : "Open Spotify & Play";
    drawScrollingLine(28, 16, 16, t, animFrame);
    drawScrollingLine(28, 28, 16, a, animFrame);
  } else {
    s_display.setCursor(28, 16);
    s_display.print(BT_DEVICE_NAME);
    s_display.setCursor(28, 28);
    s_display.print("Connect via phone");
  }

  // Animated 8-band equalizer bars or exit hint when waiting
  s_display.drawFastHLine(0, 40, OLED_WIDTH, SSD1306_WHITE);
  if (connected) {
    const int16_t baseLineY = 63;
    const int16_t maxBarH = 20;
    for (uint8_t i = 0; i < 8; i++) {
      int16_t bx = 4 + i * 15;
      uint8_t val = eqBars ? eqBars[i] : 0;
      uint8_t pk  = eqPeaks ? eqPeaks[i] : val;
      int16_t h = (int16_t)((val * maxBarH) / 100);
      int16_t ph = (int16_t)((pk * maxBarH) / 100);
      if (h > maxBarH) h = maxBarH;
      if (ph > maxBarH) ph = maxBarH;

      if (h > 0) {
        s_display.fillRect(bx, baseLineY - h + 1, 11, h, SSD1306_WHITE);
      } else {
        s_display.drawFastHLine(bx, baseLineY, 11, SSD1306_WHITE);
      }

      if (ph > 1) {
        s_display.drawFastHLine(bx, baseLineY - ph, 11, SSD1306_WHITE);
      }
    }
  } else {
    s_display.setCursor(4, 44);
    s_display.print("1x:Play  2x:Next");
    s_display.setCursor(4, 54);
    s_display.print("Mode BTN: Voice Mode");
  }

  s_display.display();
}

void OledUI::showTestFrame(uint32_t frameCounter, bool i2cOk) {
  if (!_ready) return;
  s_display.clearDisplay();
  s_display.drawRect(0, 0, OLED_WIDTH, OLED_HEIGHT, SSD1306_WHITE);
  drawHeaderBar("OLED TEST", i2cOk ? "0x3C OK" : "ERR");

  s_display.setTextSize(1);
  s_display.setCursor(6, 18);
  s_display.print("HW-239 SSD1306 128x64");

  s_display.setCursor(6, 30);
  s_display.printf("Frame: %lu", (unsigned long)frameCounter);

  uint8_t bar = (uint8_t)((frameCounter * 8) % (OLED_WIDTH - 16));
  s_display.drawRect(6, 44, OLED_WIDTH - 12, 10, SSD1306_WHITE);
  s_display.fillRect(8, 46, bar, 6, SSD1306_WHITE);
  s_display.display();
}
