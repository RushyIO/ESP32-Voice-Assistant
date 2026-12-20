#include "bt_player.h"
#include "config.h"
#include "oled_ui.h"

#if TEST_MODE == TEST_MODE_NONE

#include <BluetoothA2DPSink.h>
#include <math.h>
#include <string.h>

namespace {

static BluetoothA2DPSink* s_a2dp = nullptr;

static volatile bool s_btConnected = false;
static volatile bool s_btPlaying = false;
static volatile uint8_t s_eqTarget[8] = {0};

static char s_trackTitle[64] = {0};
static char s_trackArtist[64] = {0};

// Lightweight 4-band split state for real-time OLED equalizer
static float s_lp1 = 0.0f;
static float s_lp2 = 0.0f;
static float s_lp3 = 0.0f;

static void onAudioStream(const uint8_t* data, uint32_t length) {
  if (!data || length < 8) return;

  const int16_t* pcm = (const int16_t*)data;
  uint32_t frames = length / 4; // Stereo 16-bit (L + R)

  uint32_t acc[8] = {0};
  uint32_t count = 0;

  // Subsample by 4 (~11 kHz effective) for minimal CPU load in BT callback
  for (uint32_t i = 0; i < frames; i += 4) {
    int32_t mono = ((int32_t)pcm[i * 2] + (int32_t)pcm[i * 2 + 1]) >> 1;
    float x = (float)mono;

    s_lp1 += 0.06f * (x - s_lp1);   // Sub-bass / kick
    s_lp2 += 0.20f * (x - s_lp2);   // Bass / low-mid
    s_lp3 += 0.48f * (x - s_lp3);   // Mid / vocal

    float b0 = fabsf(s_lp1);
    float b1 = fabsf(s_lp2 - s_lp1);
    float b2 = fabsf(s_lp3 - s_lp2);
    float b3 = fabsf(x - s_lp3);

    acc[0] += (uint32_t)b0;
    acc[1] += (uint32_t)(b0 * 0.65f + b1 * 0.55f);
    acc[2] += (uint32_t)b1;
    acc[3] += (uint32_t)(b1 * 0.55f + b2 * 0.60f);
    acc[4] += (uint32_t)b2;
    acc[5] += (uint32_t)(b2 * 0.65f + b3 * 0.50f);
    acc[6] += (uint32_t)(b3 * 0.85f);
    acc[7] += (uint32_t)(b3 * 1.15f);
    count++;
  }

  if (count == 0) return;

  for (uint8_t b = 0; b < 8; b++) {
    uint32_t avg = acc[b] / count;
    // Scale energy into 0..100% range for OLED bars
    uint32_t pct = (avg * 100UL) / 4800UL;
    if (pct > 100) pct = 100;
    if (pct > s_eqTarget[b]) {
      s_eqTarget[b] = (uint8_t)pct;
    }
  }
}

static void onAvrcMetadata(uint8_t id, const uint8_t* text) {
  if (!text) return;
  const char* str = (const char*)text;
  if (id == ESP_AVRC_MD_ATTR_TITLE) {
    strncpy(s_trackTitle, str, sizeof(s_trackTitle) - 1);
    s_trackTitle[sizeof(s_trackTitle) - 1] = '\0';
    Serial.printf("[BT] Title: %s\n", s_trackTitle);
  } else if (id == ESP_AVRC_MD_ATTR_ARTIST) {
    strncpy(s_trackArtist, str, sizeof(s_trackArtist) - 1);
    s_trackArtist[sizeof(s_trackArtist) - 1] = '\0';
    Serial.printf("[BT] Artist: %s\n", s_trackArtist);
  }
}

static void onConnectionState(esp_a2d_connection_state_t state, void* ptr) {
  (void)ptr;
  s_btConnected = (state == ESP_A2D_CONNECTION_STATE_CONNECTED);
  if (!s_btConnected) {
    s_btPlaying = false;
    s_trackTitle[0] = '\0';
    s_trackArtist[0] = '\0';
  }
  Serial.printf("[BT] Connection state: %d (connected=%s)\n",
                (int)state, s_btConnected ? "YES" : "NO");
}

static void onAudioState(esp_a2d_audio_state_t state, void* ptr) {
  (void)ptr;
  s_btPlaying = (state == ESP_A2D_AUDIO_STATE_STARTED);
  Serial.printf("[BT] Audio state: %s\n", s_btPlaying ? "PLAYING" : "STOPPED/PAUSED");
}

} // namespace

bool BtPlayer::begin() {
  if (s_a2dp != nullptr) return true;

  s_a2dp = new BluetoothA2DPSink();
  if (!s_a2dp) return false;

  i2s_pin_config_t pins = {};
  pins.bck_io_num = PIN_I2S_BCLK;
  pins.ws_io_num = PIN_I2S_LRC;
  pins.data_out_num = PIN_I2S_DIN;
  pins.data_in_num = I2S_PIN_NO_CHANGE;

  s_a2dp->set_pin_config(pins);
  s_a2dp->set_auto_reconnect(true, 3);
  s_a2dp->set_volume(BT_INITIAL_VOLUME);
  s_a2dp->set_avrc_metadata_attribute_mask(ESP_AVRC_MD_ATTR_TITLE | ESP_AVRC_MD_ATTR_ARTIST);
  s_a2dp->set_avrc_metadata_callback(onAvrcMetadata);
  s_a2dp->set_on_connection_state_changed(onConnectionState);
  s_a2dp->set_on_audio_state_changed(onAudioState);
  s_a2dp->set_stream_reader(onAudioStream, true);

  s_a2dp->start(BT_DEVICE_NAME);
  Serial.printf("[BT] A2DP Sink started as \"%s\" (btStarted=%s, free heap=%lu)\n",
                BT_DEVICE_NAME, btStarted() ? "YES" : "NO", (unsigned long)ESP.getFreeHeap());
  return btStarted();
}

void BtPlayer::stop() {
  if (s_a2dp) {
    s_a2dp->end(true);
    delete s_a2dp;
    s_a2dp = nullptr;
  }
  s_btConnected = false;
  s_btPlaying = false;
}

void BtPlayer::updateDisplay(OledUI& oled) {
  static uint8_t s_bars[8] = {0};
  static uint8_t s_peaks[8] = {0};
  static uint32_t s_animFrame = 0;

  for (uint8_t i = 0; i < 8; i++) {
    uint8_t target = s_btPlaying ? s_eqTarget[i] : 0;
    s_eqTarget[i] = 0; // Reset peak capture for next OLED frame

    if (target >= s_bars[i]) {
      s_bars[i] = target;
    } else {
      s_bars[i] = (s_bars[i] > 10) ? (s_bars[i] - 10) : 0;
    }

    if (s_bars[i] >= s_peaks[i]) {
      s_peaks[i] = s_bars[i];
    } else if (s_peaks[i] > 3) {
      s_peaks[i] -= 3;
    } else {
      s_peaks[i] = 0;
    }
  }

  oled.showMusicPlayer(s_btConnected, s_btPlaying, s_trackTitle, s_trackArtist,
                       s_bars, s_peaks, s_animFrame++);
}

void BtPlayer::togglePlayPause() {
  if (!s_a2dp || !s_btConnected) return;
  if (s_btPlaying) {
    s_a2dp->pause();
  } else {
    s_a2dp->play();
  }
}

void BtPlayer::nextTrack() {
  if (!s_a2dp || !s_btConnected) return;
  s_a2dp->next();
}

bool BtPlayer::isConnected() const { return s_btConnected; }
bool BtPlayer::isPlaying() const { return s_btPlaying; }

#else

bool BtPlayer::begin() { return false; }
void BtPlayer::stop() {}
void BtPlayer::updateDisplay(OledUI&) {}
void BtPlayer::togglePlayPause() {}
void BtPlayer::nextTrack() {}
bool BtPlayer::isConnected() const { return false; }
bool BtPlayer::isPlaying() const { return false; }

#endif
