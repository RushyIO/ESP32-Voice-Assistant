# Backend Setup Guide (Google Apps Script)

This serverless backend acts as a secure bridge between the ESP32 and:
1. **Groq Whisper (`whisper-large-v3-turbo`)** for fast speech-to-text transcription.
2. **Gemini (`gemini-2.5-flash`)** (or **Groq Llama 3.3 70B** fallback) for structured JSON intent/date extraction.
3. **Google Calendar (`CalendarApp`)** for storing meetings, important dates, and reminders—plus serving due alerts back to the ESP32.

Keeping API keys in Google Apps Script **Script Properties** ensures your Groq/Gemini keys are never stored on the ESP32 flash.

---

## 1. Create the Apps Script Project
1. Open [script.google.com](https://script.google.com) and click **New project**.
2. Rename the project to `ESP32 Voice Assistant Backend`.
3. Replace the default `Code.gs` contents with [`Code.gs`](./Code.gs).
4. Click **Save** (`Ctrl+S`).

## 2. Configure Script Properties (API Keys & Secret)
1. In the left sidebar, click **Project Settings** (gear icon).
2. Scroll to **Script Properties** -> **Add script property** and add:

| Property | Required | Example / Notes |
|---|---|---|
| `APP_SECRET` | Yes | Any strong random string (must match `BACKEND_SECRET` in `secrets.h`) |
| `GROQ_API_KEY` | Yes | Free key from [console.groq.com](https://console.groq.com) |
| `GEMINI_API_KEY` | Recommended | Free key from [aistudio.google.com](https://aistudio.google.com) (falls back to Groq Llama if omitted) |
| `TIMEZONE` | Optional | Default `Asia/Kolkata` |
| `TZ_OFFSET` | Optional | Default `+05:30` |
| `CALENDAR_ID` | Optional | Default `primary` |

## 3. Deploy as a Web App
1. Click **Deploy** -> **New deployment**.
2. Click the gear icon next to *Select type* -> choose **Web app**.
3. Set:
   - **Description:** `v1`
   - **Execute as:** `Me`
   - **Who has access:** `Anyone` *(required so the ESP32 can call it without OAuth browser login; protected by `APP_SECRET`)*.
4. Click **Deploy**, then **Authorize access** and grant Google Calendar + external request permissions.
5. Copy the generated **Web app URL** (`https://script.google.com/macros/s/.../exec`) into `firmware/include/secrets.h` as `BACKEND_WEBAPP_URL`.

> **Important:** Whenever you edit `Code.gs`, create a **New deployment** (or **Manage deployments** -> edit -> **New version**) so the live `/exec` URL picks up your changes.

---

## 4. Quick Verification with `curl`

### Test Text -> Calendar (`POST`)
```bash
curl -L -X POST "https://script.google.com/macros/s/YOUR_DEPLOYMENT_ID/exec" \
  -H "Content-Type: application/json" \
  -d '{"secret":"YOUR_APP_SECRET","text":"Remind me to drink water in 3 minutes"}'
```

Expected response:
```json
{
  "ok": true,
  "transcript": "Remind me to drink water in 3 minutes",
  "intent": "set_reminder",
  "title": "Drink Water",
  "spoken_alert": "It is time to drink water!",
  "datetime": "2026-12-16T14:40:00+05:30",
  "display_time": "16 Dec 02:40 PM",
  "event_id": "..."
}
```

### Test Free-Tier TTS Audio (`GET`)
```bash
curl -L "https://script.google.com/macros/s/YOUR_DEPLOYMENT_ID/exec?secret=YOUR_APP_SECRET&tts=Please+drink+water"
```

### Test Reminder Polling (`GET`)
```bash
curl -L "https://script.google.com/macros/s/YOUR_DEPLOYMENT_ID/exec?secret=YOUR_APP_SECRET"
```
