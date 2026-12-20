#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_bt.h>
#include <esp_system.h>
#include <time.h>
#include <string.h>

#include "config.h"
#include "oled_ui.h"
#include "audio_in.h"
#include "audio_out.h"
#include "cloud_client.h"
#include "bt_player.h"
#include "hw_tests.h"

#if __has_include("secrets.h")
  #include "secrets.h"
#else
  #include "secrets.example.h"
#endif

static OledUI      s_oled;
static AudioInput  s_audioIn;
static AudioOutput s_audioOut;
static CloudClient s_cloud;
static BtPlayer    s_btPlayer;

#if TEST_MODE == TEST_MODE_NONE

static bool s_bluetoothMode = false;
static bool s_btClearedPref = false;

enum class AppState : uint8_t {
  IDLE,
  LISTENING,
  PROCESSING,
  RESULT,
  ALERT
};

enum class AlertPhase : uint8_t {
  SPEAK,
  LISTEN_ACK,
  PAUSE
};

static AppState   s_state = AppState::IDLE;
static AlertPhase s_alertPhase = AlertPhase::SPEAK;
static uint32_t   s_stateEnteredMs = 0;
static uint32_t   s_phaseEnteredMs = 0;
static uint32_t   s_lastUiTickMs = 0;
static uint32_t   s_lastPollMs = 0;
static uint32_t   s_lastWifiRetryMs = 0;
static bool       s_forcePollSoon = false;
static bool       s_wasWifiConnected = false;

// Bluetooth button gesture tracking (single=play/pause, double=next, hold 2s=exit)
static uint32_t s_btPressStartMs = 0;
static bool     s_btHoldHandled = false;
static uint8_t  s_btClickCount = 0;
static uint32_t s_btLastReleaseMs = 0;

// Cached next upcoming event & active alert
static bool         s_hasNextEvent = false;
static ReminderItem s_nextEvent;
static ReminderItem s_activeAlert;

// Ring buffer of recently alerted event IDs to avoid duplicate chimes
static constexpr size_t kAlertHistoryMax = 16;
static char   s_alertedIds[kAlertHistoryMax][80] = {{0}};
static size_t s_alertedWriteIdx = 0;

// Debounced active-LOW push button helper
struct ButtonTracker {
  bool stablePressed = false;
  bool lastRaw = false;
  uint32_t lastChangeMs = 0;
  bool justPressed = false;
  bool justReleased = false;

  void update(uint8_t pin) {
    justPressed = false;
    justReleased = false;
    bool raw = (digitalRead(pin) == LOW);
    uint32_t now = millis();
    if (raw != lastRaw) {
      lastRaw = raw;
      lastChangeMs = now;
    }
    uint32_t debounceMs = raw ? 35 : 90;
    if ((now - lastChangeMs) >= debounceMs && raw != stablePressed) {
      stablePressed = raw;
      if (stablePressed) justPressed = true;
      else               justReleased = true;
    }
  }
};

static ButtonTracker s_btn;
static ButtonTracker s_modeBtn;

static void rebootToMode(uint8_t mode) {
  Preferences prefs;
  if (prefs.begin("va_mode", false)) {
    prefs.putUChar("bt", mode);
    prefs.end();
  }
  delay(250);
  ESP.restart();
}

static bool wasAlreadyAlerted(const char* id) {
  if (!id || !id[0]) return false;
  for (size_t i = 0; i < kAlertHistoryMax; i++) {
    if (strncmp(s_alertedIds[i], id, sizeof(s_alertedIds[i])) == 0) {
      return true;
    }
  }
  return false;
}

static void markAlerted(const char* id) {
  if (!id || !id[0]) return;
  strncpy(s_alertedIds[s_alertedWriteIdx], id, sizeof(s_alertedIds[0]) - 1);
  s_alertedIds[s_alertedWriteIdx][sizeof(s_alertedIds[0]) - 1] = '\0';
  s_alertedWriteIdx = (s_alertedWriteIdx + 1) % kAlertHistoryMax;
}

static void connectWiFi() {
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  Serial.printf("[WiFi] Connecting to %s", WIFI_SSID);
  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && (millis() - start) < 15000) {
    delay(250);
    Serial.print('.');
  }
  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("[WiFi] Connected! IP=%s, RSSI=%d dBm\n",
                  WiFi.localIP().toString().c_str(), WiFi.RSSI());
  } else {
    Serial.println("[WiFi] Initial connection timed out; will retry in background.");
  }
}

static void syncNtpClock() {
  configTzTime(TZ_POSIX_IST, NTP_SERVER_1, NTP_SERVER_2);
  struct tm tmNow;
  if (getLocalTime(&tmNow, 4000)) {
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tmNow);
    Serial.printf("[NTP] Synced IST: %s\n", buf);
  } else {
    Serial.println("[NTP] Sync pending...");
  }
}

static void enterState(AppState nextState) {
  s_state = nextState;
  s_stateEnteredMs = millis();
  s_phaseEnteredMs = s_stateEnteredMs;
  s_lastUiTickMs = 0;
}

static void renderIdleScreen() {
  char timeStr[16] = "--:--";
  char dateStr[16] = "SYNCING";
  struct tm tmNow;
  if (getLocalTime(&tmNow, 0)) {
    strftime(timeStr, sizeof(timeStr), "%I:%M%p", &tmNow);
    strftime(dateStr, sizeof(dateStr), "%a %d %b", &tmNow);
  }
  int rssi = (WiFi.status() == WL_CONNECTED) ? WiFi.RSSI() : 0;
  s_oled.showIdle(
    timeStr,
    dateStr,
    rssi,
    s_hasNextEvent ? s_nextEvent.title : nullptr,
    s_hasNextEvent ? s_nextEvent.timeStr : nullptr
  );
}

static void runReminderPoll() {
  if (WiFi.status() != WL_CONNECTED) return;

  PollResult poll;
  if (!s_cloud.pollReminders(poll)) {
    Serial.printf("[Poll] Failed: %s\n", poll.error);
    return;
  }

  s_hasNextEvent = poll.hasNext;
  if (poll.hasNext) {
    s_nextEvent = poll.next;
  }
  Serial.printf("[Poll] OK (due=%u, next=%s)\n",
                (unsigned)poll.dueCount,
                poll.hasNext ? poll.next.title : "none");

  for (uint8_t i = 0; i < poll.dueCount; i++) {
    if (!wasAlreadyAlerted(poll.due[i].id)) {
      markAlerted(poll.due[i].id);
      s_activeAlert = poll.due[i];
      const char* phrase = s_activeAlert.spokenAlert[0]
        ? s_activeAlert.spokenAlert
        : s_activeAlert.title;

      Serial.printf("[Alert] Due now: %s | Spoken: \"%s\"\n",
                    s_activeAlert.title, phrase);

      s_oled.showAlert(s_activeAlert.title, s_activeAlert.timeStr, true, "Fetching voice...");
      s_cloud.fetchReminderTts(phrase, s_audioIn);

      enterState(AppState::ALERT);
      s_alertPhase = AlertPhase::SPEAK;
      return;
    }
  }
}

static void switchToBluetoothMode() {
  Serial.println("[Mode] Switching -> Bluetooth Spotify Mode");
  s_audioOut.playSuccessChime();
  s_oled.showBoot("BLUETOOTH MODE", BT_DEVICE_NAME);
  delay(500);
  rebootToMode(1);
}

static void switchToVoiceMode() {
  Serial.println("[Mode] Switching -> Voice Assistant Mode");
  s_oled.showBoot("VOICE ASSISTANT", "Switching mode...");
  s_btPlayer.stop();
  rebootToMode(0);
}

static void handleBluetoothLoop() {
  uint32_t now = millis();
  s_btn.update(PIN_PTT_BUTTON);
  s_modeBtn.update(PIN_MODE_BUTTON);

  if (s_modeBtn.justPressed) {
    switchToVoiceMode();
    return;
  }

  if (s_btn.justPressed) {
    s_btPressStartMs = now;
    s_btHoldHandled = false;
  }

  // Clear NVS BT flag once stably in BT mode so next power-on boots to Voice Mode
  if (!s_btClearedPref && millis() > 4000) {
    s_btClearedPref = true;
    Preferences prefs;
    if (prefs.begin("va_mode", false)) {
      prefs.putUChar("bt", 0);
      prefs.end();
    }
  }

  // Hold PTT 2s -> also return cleanly to Voice Assistant Mode
  if (s_btn.stablePressed && !s_btHoldHandled && (now - s_btPressStartMs) >= BT_EXIT_HOLD_MS) {
    s_btHoldHandled = true;
    switchToVoiceMode();
    return;
  }

  if (s_btn.justReleased && !s_btHoldHandled) {
    s_btClickCount++;
    s_btLastReleaseMs = now;
  }

  if (s_btClickCount > 0 && (now - s_btLastReleaseMs) >= 350UL) {
    if (s_btClickCount >= 2) {
      Serial.println("[BT] Double press -> Next Track");
      s_btPlayer.nextTrack();
    } else {
      Serial.println("[BT] Single press -> Play/Pause");
      s_btPlayer.togglePlayPause();
    }
    s_btClickCount = 0;
  }

  if ((now - s_lastUiTickMs) >= 65UL) {
    s_lastUiTickMs = now;
    s_btPlayer.updateDisplay(s_oled);
  }

  delay(10);
}

#endif // TEST_MODE == TEST_MODE_NONE

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\n========================================");
  Serial.println("  ESP32 Voice Assistant");
  Serial.printf("  Reset reason: %d | Free Heap: %lu bytes\n",
                (int)esp_reset_reason(), (unsigned long)ESP.getFreeHeap());
  Serial.println("========================================");

#if TEST_MODE == TEST_MODE_OLED
  runOledHardwareTest(s_oled);
#elif TEST_MODE == TEST_MODE_SPEAKER
  runSpeakerHardwareTest(s_audioOut, s_oled);
#elif TEST_MODE == TEST_MODE_MIC
  runMicHardwareTest(s_audioIn, s_oled);
#else
  pinMode(PIN_PTT_BUTTON, INPUT_PULLUP);
  pinMode(PIN_MODE_BUTTON, INPUT_PULLUP);

  // Check NVS mode flag: only enter Bluetooth Mode after an intentional software reboot
  uint8_t requestedBtMode = 0;
  {
    Preferences prefs;
    if (prefs.begin("va_mode", false)) {
      requestedBtMode = prefs.getUChar("bt", 0);
      if (esp_reset_reason() != ESP_RST_SW && requestedBtMode != 0) {
        prefs.putUChar("bt", 0);
        requestedBtMode = 0;
      }
      prefs.end();
    }
  }

  if (esp_reset_reason() == ESP_RST_SW && requestedBtMode == 1) {
    s_bluetoothMode = true;
    s_btClearedPref = false;
    Serial.println("[Mode] Starting Bluetooth Spotify Player Mode");

    if (!s_oled.begin()) {
      Serial.println("[OLED] SSD1306 init failed at 0x3C!");
    } else {
      s_oled.showBoot("BLUETOOTH MODE", BT_DEVICE_NAME);
    }

    bool btOk = s_btPlayer.begin();
    Serial.printf("[Mode] BtPlayer begin=%s\n", btOk ? "OK" : "FAILED");
    s_lastUiTickMs = 0;
    return;
  }

  s_bluetoothMode = false;

  // Reclaim unused BT controller RAM while in Voice Assistant Mode (restored on reboot)
  esp_bt_mem_release(ESP_BT_MODE_BTDM);
  Serial.printf("[Mode] Voice Assistant Mode (heap after BT release=%lu)\n",
                (unsigned long)ESP.getFreeHeap());

  if (!s_oled.begin()) {
    Serial.println("[OLED] SSD1306 init failed at 0x3C!");
  } else {
    s_oled.showBoot("Initializing...", "Audio & Wi-Fi");
  }

  if (!s_audioOut.begin()) {
    Serial.println("[AudioOut] I2S init failed!");
  }
  if (!s_audioIn.begin()) {
    Serial.println("[AudioIn] ADC timer init failed!");
  } else {
    Serial.printf("[AudioIn] Calibrated DC offset: %ld\n", (long)s_audioIn.getDcOffset());
  }

  s_oled.showBoot("Connecting Wi-Fi...", WIFI_SSID);
  connectWiFi();
  if (WiFi.status() == WL_CONNECTED) {
    s_wasWifiConnected = true;
    s_oled.showBoot("Syncing IST Clock...", NTP_SERVER_1);
    syncNtpClock();
    s_audioOut.playStartupChime();
    s_forcePollSoon = true;
  } else {
    s_oled.showBoot("Wi-Fi Offline", "Retrying in BG...");
    delay(1200);
  }

  Serial.printf("[Heap] Free after init (WAV=%u B): %lu (maxBlock=%lu)\n",
                (unsigned)WAV_BUFFER_TOTAL_BYTES,
                (unsigned long)ESP.getFreeHeap(),
                (unsigned long)ESP.getMaxAllocHeap());

  enterState(AppState::IDLE);
  renderIdleScreen();
#endif
}

void loop() {
#if TEST_MODE != TEST_MODE_NONE
  delay(100);
  return;
#else
  if (s_bluetoothMode) {
    if (Serial.available()) {
      int ch = Serial.read();
      if (ch == 'v' || ch == 'V') {
        s_btPlayer.stop();
        rebootToMode(0);
      }
    }
    handleBluetoothLoop();
    return;
  }

  if (Serial.available()) {
    int ch = Serial.read();
    if (ch == 'b' || ch == 'B') {
      Serial.println("[Debug] Serial 'b' -> switching to Bluetooth Mode");
      rebootToMode(1);
    } else if (ch == '?') {
      Serial.printf("[Status] mode=VOICE state=%d wifi=%d heap=%lu maxBlock=%lu\n",
                    (int)s_state, (int)WiFi.status(),
                    (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMaxAllocHeap());
    }
  }

  s_btn.update(PIN_PTT_BUTTON);
  s_modeBtn.update(PIN_MODE_BUTTON);
  uint32_t now = millis();

  // Dedicated Mode Switch Button (GPIO 18): instant switch to Bluetooth Spotify Mode
  if (s_modeBtn.justPressed && s_state != AppState::LISTENING && s_state != AppState::PROCESSING) {
    if (s_audioIn.isRecording()) s_audioIn.stopRecording();
    switchToBluetoothMode();
    return;
  }

  // Keep Wi-Fi alive in background and sync NTP when connection comes up
  bool wifiUp = (WiFi.status() == WL_CONNECTED);
  if (wifiUp && !s_wasWifiConnected) {
    s_wasWifiConnected = true;
    Serial.printf("[WiFi] Connected in BG! IP=%s\n", WiFi.localIP().toString().c_str());
    syncNtpClock();
    s_forcePollSoon = true;
  } else if (!wifiUp) {
    s_wasWifiConnected = false;
    if (s_state == AppState::IDLE && (now - s_lastWifiRetryMs) >= 15000UL) {
      s_lastWifiRetryMs = now;
      Serial.println("[WiFi] Reconnecting...");
      WiFi.disconnect(false);
      WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    }
  }

  switch (s_state) {
    case AppState::IDLE: {
      if (s_btn.justPressed) {
        Serial.println("[BTN] PTT pressed -> LISTENING");
        s_oled.showListening(0.0f, (float)AUDIO_MAX_SECONDS, 0);
        s_audioOut.playListenStartCue();
        s_audioIn.startRecording(false);
        enterState(AppState::LISTENING);
        break;
      }

      if ((now - s_lastUiTickMs) >= 500UL) {
        s_lastUiTickMs = now;
        renderIdleScreen();
      }

      if (s_forcePollSoon || (now - s_lastPollMs) >= REMINDER_POLL_INTERVAL_MS) {
        s_forcePollSoon = false;
        s_lastPollMs = now;
        runReminderPoll();
      }
      break;
    }

    case AppState::LISTENING: {
      if ((now - s_lastUiTickMs) >= 80UL) {
        s_lastUiTickMs = now;
        float elapsed = (float)s_audioIn.getRecordedMs() / 1000.0f;
        uint8_t lvl = s_audioIn.getLevelPercent();
        s_oled.showListening(elapsed, (float)AUDIO_MAX_SECONDS, lvl);
      }

      if (s_btn.justReleased || !s_btn.stablePressed || s_audioIn.isBufferFull()) {
        s_audioIn.stopRecording();
        s_audioOut.playListenStopCue();

        uint32_t recMs = s_audioIn.getRecordedMs();
        Serial.printf("[AudioIn] Captured %lu ms (%u bytes WAV)\n",
                      (unsigned long)recMs, (unsigned)s_audioIn.getWavSizeBytes());

        if (recMs < AUDIO_MIN_MS) {
          s_oled.showResultError("Hold button longer to speak");
          enterState(AppState::RESULT);
        } else {
          enterState(AppState::PROCESSING);
        }
      }
      break;
    }

    case AppState::PROCESSING: {
      s_oled.showProcessing(1, "Sending to cloud...");
      CommandResult res;
      bool ok = s_cloud.uploadVoiceCommand(s_audioIn, res);

      if (ok) {
        Serial.printf("[Cloud] Parsed intent=%s, title=%s\n", res.intent, res.title);
        if (strcmp(res.intent, "connect_bluetooth") == 0) {
          switchToBluetoothMode();
        }
        s_audioOut.playSuccessChime();
        s_oled.showResultOk(res.intent, res.title, res.displayTime);
        s_forcePollSoon = true;
      } else {
        s_audioOut.playErrorCue();
        s_oled.showResultError(res.error);
      }
      enterState(AppState::RESULT);
      break;
    }

    case AppState::RESULT: {
      if (s_btn.justPressed || (now - s_stateEnteredMs) >= RESULT_DISPLAY_MS) {
        enterState(AppState::IDLE);
        renderIdleScreen();
      }
      break;
    }

    case AppState::ALERT: {
      // Physical button press dismisses alert immediately with confirmation
      if (s_btn.justPressed || (now - s_stateEnteredMs) >= ALERT_MAX_DURATION_MS) {
        if (s_audioIn.isRecording()) s_audioIn.stopRecording();
        s_audioOut.playSuccessChime();
        s_oled.showResultOk("set_reminder", "Dismissed", s_activeAlert.title);
        enterState(AppState::RESULT);
        break;
      }

      switch (s_alertPhase) {
        case AlertPhase::SPEAK: {
          s_oled.showAlert(s_activeAlert.title, s_activeAlert.timeStr, true,
                           "Speaking reminder...");
          s_audioOut.playTone(880.0f, 65, SPEAKER_VOLUME_SCALE * 0.7f);
          if (s_audioIn.getTtsLength() > 0) {
            s_audioOut.playUlaw8k(s_audioIn);
          } else {
            s_audioOut.playReminderAlert();
          }

          delay(220);
          s_audioIn.startRecording(true); // ackMode: uses chunks 3..7, keeps TTS in 0..2
          s_oled.showAlertListening(s_activeAlert.title, s_activeAlert.timeStr, 0);
          s_alertPhase = AlertPhase::LISTEN_ACK;
          s_phaseEnteredMs = millis();
          s_lastUiTickMs = millis();
          break;
        }

        case AlertPhase::LISTEN_ACK: {
          if ((now - s_lastUiTickMs) >= 100UL) {
            s_lastUiTickMs = now;
            uint8_t lvl = s_audioIn.getLevelPercent();
            s_oled.showAlertListening(s_activeAlert.title, s_activeAlert.timeStr, lvl);
          }

          if (s_audioIn.getRecordedMs() >= ACK_LISTEN_MS || s_audioIn.isBufferFull()) {
            s_audioIn.stopRecording();

            uint32_t voiceSamples = 0;
            int32_t peak = 0;
            bool hasVoice = s_audioIn.hasVoiceActivity(voiceSamples, peak);
            Serial.printf("[AlertVAD] voiceSamples=%lu, peak=%ld, active=%s\n",
                          (unsigned long)voiceSamples, (long)peak, hasVoice ? "YES" : "NO");

            if (hasVoice) {
              s_oled.showAlert(s_activeAlert.title, s_activeAlert.timeStr, true,
                               "Checking 'OK'...");
              bool ack = false;
              char transcript[64] = {0};
              if (s_cloud.checkAckVoice(s_audioIn, ack, transcript, sizeof(transcript))) {
                Serial.printf("[Ack] Heard: \"%s\" -> ack=%s\n",
                              transcript, ack ? "TRUE" : "FALSE");
                if (ack) {
                  s_audioOut.playSuccessChime();
                  s_oled.showResultOk("set_reminder", "Acknowledged!", s_activeAlert.title);
                  enterState(AppState::RESULT);
                  break;
                }
              }
            }

            s_alertPhase = AlertPhase::PAUSE;
            s_phaseEnteredMs = millis();
            s_lastUiTickMs = 0;
          }
          break;
        }

        case AlertPhase::PAUSE: {
          if ((now - s_phaseEnteredMs) >= ALERT_REPEAT_PAUSE_MS) {
            s_alertPhase = AlertPhase::SPEAK;
            s_phaseEnteredMs = now;
          }
          break;
        }
      }
      break;
    }
  }

  delay(10);
#endif
}
