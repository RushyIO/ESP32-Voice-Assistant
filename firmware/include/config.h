#pragma once

// ============================================================================
// Build / Test Mode Selection
// ============================================================================
// 0 = Full Production Firmware (Phase 2)
// 1 = Phase 1a: OLED Display Hardware Test
// 2 = Phase 1b: MAX98357A I2S Speaker Test
// 3 = Phase 1c: MAX4466 16kHz ADC & DC Offset Test
#ifndef TEST_MODE
#define TEST_MODE 0
#endif

#define TEST_MODE_NONE    0
#define TEST_MODE_OLED    1
#define TEST_MODE_SPEAKER 2
#define TEST_MODE_MIC     3

// ============================================================================
// Finalized Hardware Pinout (ESP32 WROOM / DevKit, No PSRAM)
// ============================================================================
// OLED (HW-239 0.96" SSD1306 I2C)
#define PIN_OLED_SDA      21
#define PIN_OLED_SCL      22
#define OLED_I2C_ADDR     0x3C
#define OLED_WIDTH        128
#define OLED_HEIGHT       64

// I2S Speaker Amplifier (MAX98357A -> 8-ohm 0.5W Speaker)
#define PIN_I2S_DIN       25
#define PIN_I2S_BCLK      26
#define PIN_I2S_LRC       27

// Electret Microphone Amplifier (MAX4466 Analog -> ADC1_CHANNEL_6)
// ADC1 is mandatory because ADC2 conflicts with Wi-Fi on ESP32.
#define PIN_MIC_ADC       34
#define MIC_ADC1_CHANNEL  ADC1_CHANNEL_6

// Push-to-Talk Tactile Button (active LOW with internal pull-up)
#define PIN_PTT_BUTTON    4

// Dedicated Mode Switch Tactile Button (Voice Assistant <-> Bluetooth Spotify)
// Connected between GPIO 18 and GND (active LOW with internal pull-up)
#define PIN_MODE_BUTTON   18

// ============================================================================
// Audio Capture & Playback Parameters (DRAM-safe for No-PSRAM ESP32)
// ============================================================================
// Mic capture at 8 kHz 16-bit mono (4s = 64,000 B) leaves ~165 KB free DRAM
// so WiFiClientSecure (mbedTLS) never hits -32512 SSL_ALLOC_FAILED.
// Groq Whisper natively supports 8 kHz WAV speech.
#define AUDIO_IN_SAMPLE_RATE    8000
#define AUDIO_OUT_SAMPLE_RATE   16000
#define AUDIO_BITS_PER_SAMPLE   16
#define AUDIO_CHANNELS          1

#define AUDIO_MAX_SECONDS       4
#define AUDIO_MIN_MS            500
#define WAV_HEADER_SIZE         44
#define AUDIO_SAMPLES_PER_CHUNK (AUDIO_IN_SAMPLE_RATE / 2)    // 0.5s per chunk = 4,000 samples
#define AUDIO_BYTES_PER_CHUNK   (AUDIO_SAMPLES_PER_CHUNK * 2) // 8,000 bytes per chunk
#define AUDIO_CHUNK_COUNT       (AUDIO_MAX_SECONDS * 2)       // 8 chunks = 4.0s (64,000 B)
#define AUDIO_TTS_CHUNKS        3                             // Chunks 0..2 = 24,000 B (3.0s u-law TTS)
#define AUDIO_TTS_MAX_BYTES     (AUDIO_TTS_CHUNKS * AUDIO_BYTES_PER_CHUNK)
#define AUDIO_MAX_SAMPLES       (AUDIO_IN_SAMPLE_RATE * AUDIO_MAX_SECONDS)
#define AUDIO_PCM_MAX_BYTES     (AUDIO_MAX_SAMPLES * 2)
#define WAV_BUFFER_TOTAL_BYTES  (WAV_HEADER_SIZE + AUDIO_PCM_MAX_BYTES)

// Voice activity detection (VAD) & alert repetition during "Say OK" loop
#define ACK_LISTEN_MS           2500
#define ACK_VAD_SAMPLE_THRESH   2800
#define ACK_VAD_MIN_SAMPLES     120
#define ALERT_REPEAT_PAUSE_MS   400UL
#define ALERT_MAX_DURATION_MS   300000UL  // 5-minute safety cap

// MAX4466 software gain & DC calibration
#define MIC_CALIB_SAMPLES       512
#define MIC_SOFTWARE_GAIN       10       // Multiplier on 12-bit centered ADC delta
#define MIC_NOISE_GATE_DELTA    8        // Deadband around DC midpoint (raw ADC counts)

// MAX98357A speaker protection: 5V supply can exceed 0.5W into 8 ohms at full scale.
#define SPEAKER_VOLUME_SCALE    0.30f    // For pure sine chimes
#define SPEAKER_VOICE_SCALE     0.65f    // For natural speech TTS (lower crest factor)

// ============================================================================
// Networking, NTP & Reminder Polling
// ============================================================================
#define NTP_SERVER_1            "pool.ntp.org"
#define NTP_SERVER_2            "time.google.com"
// POSIX TZ string for IST (UTC+05:30, no DST)
#define TZ_POSIX_IST            "IST-5:30"
#define TZ_OFFSET_ISO           "+05:30"

#define REMINDER_POLL_INTERVAL_MS  60000UL
#define RESULT_DISPLAY_MS          5000UL
#define ALERT_AUTO_DISMISS_MS      20000UL
#define HTTP_TIMEOUT_MS            25000

// Set to 1 to skip TLS cert verification (simplest for Google Apps Script redirects
// and saves heap). Set to 0 and supply root CA in cloud_client.cpp for strict pinning.
#define USE_INSECURE_TLS           1

// ============================================================================
// On-Demand Bluetooth A2DP Speaker Mode (Spotify Streaming)
// ============================================================================
#define BT_DEVICE_NAME             "ESP32 Desk Speaker"
#define BT_INITIAL_VOLUME          52        // 0..127 (safe ~40% limit for 0.5W speaker)
#define BT_EXIT_HOLD_MS            2000UL    // Hold PTT button 2s to return to Voice Mode
