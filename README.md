# ESP32 Smart Desk Voice Assistant

A push-to-talk ESP32 voice assistant that captures voice commands, transcribes and parses intent/dates in the cloud (Groq Whisper + Gemini), creates Google Calendar events (`schedule_meeting`, `save_date`, `set_reminder`), displays live IST clock & upcoming schedules on an SSD1306 OLED, and plays chime alerts via a MAX98357A I2S speaker.

## Directory Structure

```text
├── backend/
│   ├── Code.gs               # Google Apps Script Web App (Groq Whisper + Gemini + CalendarApp)
│   └── README.md             # Deployment & curl verification instructions
├── firmware/
│   ├── platformio.ini        # PlatformIO config with Phase 1 test & Phase 2 prod envs
│   ├── include/
│   │   ├── config.h          # Pinout, audio buffer sizing, NTP & polling constants
│   │   ├── secrets.example.h # Template -> copy to secrets.h
│   │   ├── oled_ui.h         # SSD1306 UI state screens
│   │   ├── audio_in.h        # MAX4466 16kHz hw_timer ADC capture + WAV header
│   │   ├── audio_out.h       # MAX98357A I2S tone & chime synthesizer
│   │   ├── cloud_client.h    # Zero-copy Base64 JSON HTTPS client
│   │   └── hw_tests.h        # Phase 1 standalone verification runners
│   └── src/
│       ├── main.cpp          # State machine & hardware test entry point
│       ├── oled_ui.cpp
│       ├── audio_in.cpp
│       ├── audio_out.cpp
│       ├── cloud_client.cpp
│       └── hw_tests.cpp
└── .gitignore
```

## Hardware Wiring

| Peripheral | Pin / Signal | ESP32 GPIO | Notes |
|---|---|---|---|
| **HW-239 OLED** (SSD1306 `0x3C`) | `VCC` / `GND` | `3.3V` / `GND` | |
| | `SDA` / `SCL` | `GPIO 21` / `GPIO 22` | 400 kHz I2C |
| **MAX98357A** I2S Amp + 8Ω 0.5W Spk | `VIN` / `GND` | `5V` / `GND` | Volume scaled to `0.30` in `config.h` |
| | `DIN` / `BCLK` / `LRC` | `GPIO 25` / `26` / `27` | 16 kHz stereo frames |
| **MAX4466** Electret Mic Amp | `VCC` / `GND` | `3.3V` / `GND` | Add 100µF + 0.1µF decoupling caps |
| | `OUT` | `GPIO 34` | `ADC1_CHANNEL_6` (safe with Wi-Fi) |
| **Push-to-Talk Button** | Tactile Switch 1 | `GPIO 4` <-> `GND` | Internal `INPUT_PULLUP` |
| **Mode Switch Button** | Tactile Switch 2 | `GPIO 18` <-> `GND` | Internal `INPUT_PULLUP` (Voice <-> Bluetooth) |

---

## Step-by-Step Bring-Up

### Phase 1 — Hardware Verification (No Wi-Fi/Backend Needed)
Using PlatformIO, flash each verification environment individually before running the full firmware:

1. **OLED Test (`test_oled`):**
   ```bash
   cd firmware
   pio run -e test_oled -t upload -t monitor
   ```
   Verifies I2C bus scan (`0x3C`) and animated SSD1306 rendering.

2. **Speaker Test (`test_speaker`):**
   ```bash
   pio run -e test_speaker -t upload -t monitor
   ```
   Plays startup chime, reminder alert, and 440 Hz reference tone over MAX98357A.

3. **Microphone Test (`test_mic`):**
   ```bash
   pio run -e test_mic -t upload -t monitor
   ```
   Calibrates the MAX4466 DC midpoint (~1800–2100 on 12-bit ADC), verifies exact `16000.0 Hz` hardware-timer sampling, and prints live peak-to-peak / level %.

*(Arduino IDE users can switch `#define TEST_MODE` in `firmware/include/config.h` between `1`, `2`, `3`, and `0`.)*

### Phase 2 — Backend & Full Voice Assistant
1. Deploy [`backend/Code.gs`](backend/Code.gs) following [`backend/README.md`](backend/README.md).
2. Copy [`firmware/include/secrets.example.h`](firmware/include/secrets.example.h) to `firmware/include/secrets.h` and fill in `WIFI_SSID`, `WIFI_PASSWORD`, `BACKEND_WEBAPP_URL`, and `BACKEND_SECRET`.
3. Flash the production firmware:
   ```bash
   cd firmware
   pio run -e esp32dev -t upload -t monitor
   ```

## Memory & Heap Design (No PSRAM)
- `s_pcmChunks` (`8 x 8,000 bytes` = 4 seconds @ 8 kHz, 16-bit mono PCM, plus a static 44-byte RIFF WAV header) is allocated once at boot in `AudioInput::begin()` to avoid overflowing ESP32's `.dram0.bss` segment while leaving **`~166 KB` free heap (`~110 KB` max contiguous block)** after Wi-Fi connects for `WiFiClientSecure` (mbedTLS).
- `Base64JsonPayloadEmitter` encodes and streams the Base64 JSON payload directly from those chunks over `WiFiClientSecure` in 1024-byte chunks with TCP backpressure retries and explicit `302` redirect handling, avoiding a second heap allocation.

## On-Demand Bluetooth Spotify Player Mode
- On boot, Bluetooth stays **OFF** so Voice Assistant Mode has full DRAM headroom.
- **Mode switching:** Press the dedicated **Mode Switch Button (`GPIO 18`)** anytime (or say *"Connect to Spotify"* / *"Connect to Bluetooth"* in Voice Mode) to toggle cleanly via `Preferences` + soft reboot (<1s) into **Bluetooth A2DP Sink Mode** (`ESP32 Desk Speaker`) using `huge_app.csv` partitioning (`3 MB` App Flash).
- The OLED displays an **animated music player** (spinning vinyl disc, scrolling Spotify song title & artist via AVRCP, and an 8-band real-time audio equalizer).
- **Button controls in Bluetooth Mode:** `GPIO 4` `1x tap` = Play/Pause, `2x tap` = Next Track; `GPIO 18` (or hold `GPIO 4` 2s) = Return to Voice Assistant Mode.
