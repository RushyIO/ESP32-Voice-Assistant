/**
 * ESP32 Voice Assistant — Google Apps Script Backend
 *
 * Endpoints:
 *   POST -> (default) Transcribes Base64 WAV via Groq Whisper, parses intent &
 *           spoken_alert via Gemini/Llama, creates Google Calendar event.
 *        -> (action="check_ack") Transcribes short reply clip and checks if the
 *           user said "OK" / confirmation to stop a repeating voice alert.
 *   GET  -> (default) Returns due reminders (with spoken_alert) & next event.
 *        -> (tts=<phrase>) Synthesizes natural female voice via free-tier
 *           Groq Orpheus TTS (with Gemini Flash TTS fallback), resamples to
 *           8 kHz G.711 u-law, and returns compact Base64 audio (~8 KB/sec).
 *
 * Required Script Properties:
 *   APP_SECRET      : Shared secret token matching secrets.h on the ESP32
 *   GROQ_API_KEY    : Groq API key (Whisper STT + Orpheus TTS + Llama fallback)
 *   GEMINI_API_KEY  : Google AI Studio API key (Gemini NLU + Flash TTS fallback)
 *
 * Optional Script Properties:
 *   TIMEZONE        : Default "Asia/Kolkata"
 *   TZ_OFFSET       : Default "+05:30"
 *   CALENDAR_ID     : Default "primary"
 *   GEMINI_MODEL    : Default "gemini-2.5-flash"
 *   GEMINI_TTS_MODEL: Default "gemini-2.5-flash-preview-tts"
 *   GROQ_STT_MODEL  : Default "whisper-large-v3-turbo"
 *   GROQ_TTS_MODEL  : Default "canopylabs/orpheus-v1-english"
 *   GROQ_TTS_VOICE  : Default "hannah" (female: hannah, autumn, diana)
 *   GEMINI_TTS_VOICE: Default "Kore"
 *   GROQ_LLM_MODEL  : Default "llama-3.3-70b-versatile"
 */
// ---------------------------------------------------------------------------
// Configuration & JSON helpers
// ---------------------------------------------------------------------------
function getCfg_(key, fallback) {
  var val = PropertiesService.getScriptProperties().getProperty(key);
  return (val !== null && val !== "") ? val : fallback;
}

function jsonOut_(obj) {
  return ContentService
    .createTextOutput(JSON.stringify(obj))
    .setMimeType(ContentService.MimeType.JSON);
}

function verifySecret_(provided) {
  var expected = getCfg_("APP_SECRET", "");
  if (!expected) {
    throw new Error("Server misconfigured: APP_SECRET is not set in Script Properties.");
  }
  return provided === expected;
}

// ---------------------------------------------------------------------------
// POST /exec — Voice command ingestion OR "OK" acknowledgement check
// ---------------------------------------------------------------------------
function doPost(e) {
  try {
    if (!e || !e.postData || !e.postData.contents) {
      return jsonOut_({ ok: false, error: "Empty request body" });
    }

    var body = JSON.parse(e.postData.contents);
    if (!verifySecret_(body.secret)) {
      return jsonOut_({ ok: false, error: "Unauthorized" });
    }

    // Fast acknowledgement check ("OK", "got it", "stop", etc.)
    if (body.action === "check_ack") {
      if (!body.audio_b64) {
        return jsonOut_({ ok: false, ack: false, error: "Missing audio_b64" });
      }
      var ackBytes = Utilities.base64Decode(body.audio_b64);
      var ackText = transcribeWithGroq_(
        ackBytes,
        body.mime || "audio/wav",
        "Short acknowledgement such as ok, okay, got it, done, stop, thank you."
      );
      var normalizedAck = ackText.replace(/[.,!?']/g, " ").replace(/\s+/g, " ").trim();
      var isAck = /\b(ok|okay|o k|k|yes|yeah|yep|got it|done|stop|thanks|thank you|alright|sure)\b/i.test(normalizedAck);
      return jsonOut_({
        ok: true,
        ack: isAck,
        transcript: ackText
      });
    }

    var tz = getCfg_("TIMEZONE", "Asia/Kolkata");
    var tzOffset = body.tz_offset || getCfg_("TZ_OFFSET", "+05:30");

    // 1. Obtain transcript (either from Base64 WAV via Groq Whisper or direct text)
    var transcript = "";
    if (body.audio_b64) {
      var mime = body.mime || "audio/wav";
      var rawBytes = Utilities.base64Decode(body.audio_b64);
      if (!rawBytes || rawBytes.length < 100) {
        return jsonOut_({ ok: false, error: "Audio payload too short" });
      }
      transcript = transcribeWithGroq_(
        rawBytes,
        mime,
        "Voice commands for scheduling meetings, saving important dates, and setting reminders."
      );
    } else if (body.text) {
      transcript = String(body.text).trim();
    } else {
      return jsonOut_({ ok: false, error: "Provide 'audio_b64' or 'text'" });
    }

    if (!transcript) {
      return jsonOut_({ ok: false, error: "Could not hear any speech" });
    }

    // 2. Parse intent, title, datetime, and spoken_alert phrase
    var parsed = parseIntentWithLLM_(transcript, tz, tzOffset);
    if (!parsed || !parsed.intent) {
      return jsonOut_({
        ok: false,
        transcript: transcript,
        error: "Could not extract command"
      });
    }

    // Mode-switch command ("Connect to Bluetooth" / "Connect to Spotify")
    if (parsed.intent === "connect_bluetooth") {
      return jsonOut_({
        ok: true,
        transcript: transcript,
        intent: "connect_bluetooth",
        title: "ESP32 Desk Speaker",
        spoken_alert: "",
        datetime: "",
        display_time: "Pair/Connect BT",
        event_id: ""
      });
    }

    if (!parsed.title || !parsed.datetime) {
      return jsonOut_({
        ok: false,
        transcript: transcript,
        error: "Could not extract event details"
      });
    }

    // 3. Create Google Calendar event
    var created = createCalendarEntry_(parsed, transcript, tz);

    return jsonOut_({
      ok: true,
      transcript: transcript,
      intent: parsed.intent,
      title: created.title,
      spoken_alert: created.spokenAlert,
      datetime: parsed.datetime,
      display_time: created.displayTime,
      event_id: created.eventId
    });
  } catch (err) {
    return jsonOut_({
      ok: false,
      error: err && err.message ? err.message : String(err)
    });
  }
}

// ---------------------------------------------------------------------------
// GET /exec?secret=... — Poll due reminders OR synthesize TTS (?tts=...)
// ---------------------------------------------------------------------------
function doGet(e) {
  try {
    var params = (e && e.parameter) ? e.parameter : {};
    if (!verifySecret_(params.secret)) {
      return jsonOut_({ ok: false, error: "Unauthorized" });
    }

    // TTS synthesis mode: ?secret=...&tts=It%27s+time+to+drink+water!
    if (params.tts) {
      var phrase = String(params.tts).trim().substring(0, 120);
      var ulawBytes = synthesizeUlaw8k_(phrase);
      return jsonOut_({
        ok: true,
        codec: "ulaw",
        sample_rate: 8000,
        samples: ulawBytes.length,
        audio_b64: Utilities.base64Encode(ulawBytes)
      });
    }

    var tz = getCfg_("TIMEZONE", "Asia/Kolkata");
    var calId = getCfg_("CALENDAR_ID", "primary");
    var cal = (calId === "primary")
      ? CalendarApp.getDefaultCalendar()
      : CalendarApp.getCalendarById(calId);

    if (!cal) {
      return jsonOut_({ ok: false, error: "Calendar not found" });
    }

    var now = new Date();
    var nowMs = now.getTime();
    var windowStart = new Date(nowMs - 90 * 1000);
    var windowEnd = new Date(nowMs + 24 * 3600 * 1000);
    var events = cal.getEvents(windowStart, windowEnd);

    var due = [];
    var nextEvt = null;
    var nextEvtMs = 0;

    for (var i = 0; i < events.length; i++) {
      var ev = events[i];
      if (ev.isAllDayEvent()) {
        continue;
      }

      var startMs = ev.getStartTime().getTime();
      var diffSec = (startMs - nowMs) / 1000;
      var rawTitle = ev.getTitle() || "Event";
      var intent = inferIntentFromEvent_(ev);
      var cleanTitle = rawTitle.replace(/^(\[REMINDER\]|⏰|📅|📌)\s*/i, "");
      var timeStr = Utilities.formatDate(ev.getStartTime(), tz, "hh:mm a");

      if (diffSec >= -65 && diffSec <= 60) {
        due.push({
          id: ev.getId(),
          title: cleanTitle.substring(0, 48),
          spoken_alert: extractSpokenAlert_(ev, cleanTitle, intent),
          time: timeStr,
          intent: intent
        });
      } else if (diffSec > 60 && (!nextEvt || startMs < nextEvtMs)) {
        nextEvtMs = startMs;
        nextEvt = {
          id: ev.getId(),
          title: cleanTitle.substring(0, 48),
          time: Utilities.formatDate(ev.getStartTime(), tz, "dd MMM hh:mm a"),
          intent: intent
        };
      }
    }

    return jsonOut_({
      ok: true,
      server_time: Utilities.formatDate(now, tz, "yyyy-MM-dd'T'HH:mm:ssXXX"),
      due: due.slice(0, 3),
      next: nextEvt
    });
  } catch (err) {
    return jsonOut_({
      ok: false,
      error: err && err.message ? err.message : String(err)
    });
  }
}

// ---------------------------------------------------------------------------
// Groq Whisper Speech-to-Text
// ---------------------------------------------------------------------------
function transcribeWithGroq_(wavBytes, mimeType, promptHint) {
  var groqKey = getCfg_("GROQ_API_KEY", "");
  if (!groqKey) {
    throw new Error("GROQ_API_KEY is not set in Script Properties.");
  }

  var model = getCfg_("GROQ_STT_MODEL", "whisper-large-v3-turbo");
  var audioBlob = Utilities.newBlob(wavBytes, mimeType, "command.wav");

  var resp = UrlFetchApp.fetch("https://api.groq.com/openai/v1/audio/transcriptions", {
    method: "post",
    headers: {
      Authorization: "Bearer " + groqKey
    },
    payload: {
      file: audioBlob,
      model: model,
      response_format: "json",
      language: "en",
      prompt: promptHint || "Voice assistant command."
    },
    muteHttpExceptions: true
  });

  var code = resp.getResponseCode();
  var text = resp.getContentText();
  if (code < 200 || code >= 300) {
    throw new Error("Groq STT failed (" + code + "): " + text.substring(0, 180));
  }

  var data = JSON.parse(text);
  return (data.text || "").trim();
}

// ---------------------------------------------------------------------------
// Free-Tier TTS -> 8 kHz G.711 u-law (max 3.0s = 24,000 bytes)
// ---------------------------------------------------------------------------
function synthesizeUlaw8k_(phrase) {
  var groqKey = getCfg_("GROQ_API_KEY", "");
  var geminiKey = getCfg_("GEMINI_API_KEY", "");
  var lastErr = "";

  // Primary: Groq Orpheus TTS (returns WAV)
  if (groqKey) {
    try {
      var wavBytes = fetchGroqOrpheusWav_(groqKey, phrase);
      return wavToUlaw8k_(wavBytes, 24000); // max 3.0s @ 8kHz
    } catch (err) {
      lastErr = err && err.message ? err.message : String(err);
    }
  }

  // Fallback: Gemini Flash TTS (returns 24 kHz 16-bit mono PCM)
  if (geminiKey) {
    var pcmInfo = fetchGeminiTtsPcm24k_(geminiKey, phrase);
    return pcm16ToUlaw8k_(pcmInfo.bytes, 0, pcmInfo.bytes.length, pcmInfo.sampleRate, 24000);
  }

  throw new Error(lastErr || "No TTS API key available.");
}

function fetchGroqOrpheusWav_(groqKey, phrase) {
  var model = getCfg_("GROQ_TTS_MODEL", "canopylabs/orpheus-v1-english");
  var voice = getCfg_("GROQ_TTS_VOICE", "hannah");

  var resp = UrlFetchApp.fetch("https://api.groq.com/openai/v1/audio/speech", {
    method: "post",
    contentType: "application/json",
    headers: {
      Authorization: "Bearer " + groqKey
    },
    payload: JSON.stringify({
      model: model,
      voice: voice,
      input: phrase,
      response_format: "wav"
    }),
    muteHttpExceptions: true
  });

  var code = resp.getResponseCode();
  if (code < 200 || code >= 300) {
    throw new Error("Groq TTS failed (" + code + "): " + resp.getContentText().substring(0, 160));
  }
  return resp.getContent();
}

function fetchGeminiTtsPcm24k_(geminiKey, phrase) {
  var model = getCfg_("GEMINI_TTS_MODEL", "gemini-2.5-flash-preview-tts");
  var voice = getCfg_("GEMINI_TTS_VOICE", "Kore");
  var url = "https://generativelanguage.googleapis.com/v1beta/models/" +
    encodeURIComponent(model) + ":generateContent?key=" + encodeURIComponent(geminiKey);

  var payload = {
    contents: [
      {
        role: "user",
        parts: [{ text: "Say warmly and clearly: " + phrase }]
      }
    ],
    generationConfig: {
      responseModalities: ["AUDIO"],
      speechConfig: {
        voiceConfig: {
          prebuiltVoiceConfig: {
            voiceName: voice
          }
        }
      }
    }
  };

  var resp = UrlFetchApp.fetch(url, {
    method: "post",
    contentType: "application/json",
    payload: JSON.stringify(payload),
    muteHttpExceptions: true
  });

  var code = resp.getResponseCode();
  var text = resp.getContentText();
  if (code < 200 || code >= 300) {
    throw new Error("Gemini TTS failed (" + code + "): " + text.substring(0, 160));
  }

  var data = JSON.parse(text);
  var inline = data.candidates[0].content.parts[0].inlineData;
  return {
    bytes: Utilities.base64Decode(inline.data),
    sampleRate: 24000
  };
}

function readU16LE_(b, off) {
  return (b[off] & 0xFF) | ((b[off + 1] & 0xFF) << 8);
}

function readU32LE_(b, off) {
  return ((b[off] & 0xFF) |
          ((b[off + 1] & 0xFF) << 8) |
          ((b[off + 2] & 0xFF) << 16) |
          ((b[off + 3] & 0xFF) << 24)) >>> 0;
}

function wavToUlaw8k_(wavBytes, maxOutSamples) {
  if (!wavBytes || wavBytes.length < 44) {
    throw new Error("Invalid TTS WAV response");
  }

  var sampleRate = 24000;
  var channels = 1;
  var bits = 16;
  var dataOff = -1;
  var dataLen = 0;

  var pos = 12;
  while (pos + 8 <= wavBytes.length) {
    var cid = String.fromCharCode(
      wavBytes[pos] & 0xFF,
      wavBytes[pos + 1] & 0xFF,
      wavBytes[pos + 2] & 0xFF,
      wavBytes[pos + 3] & 0xFF
    );
    var clen = readU32LE_(wavBytes, pos + 4);
    var bodyOff = pos + 8;

    if (cid === "fmt " && bodyOff + 16 <= wavBytes.length) {
      channels = readU16LE_(wavBytes, bodyOff + 2);
      sampleRate = readU32LE_(wavBytes, bodyOff + 4);
      bits = readU16LE_(wavBytes, bodyOff + 14);
    } else if (cid === "data") {
      dataOff = bodyOff;
      dataLen = Math.min(clen, wavBytes.length - bodyOff);
      break;
    }

    pos = bodyOff + clen + (clen & 1);
  }

  if (dataOff < 0 || bits !== 16) {
    throw new Error("Unsupported WAV format (bits=" + bits + ")");
  }

  return pcm16ToUlaw8k_(wavBytes, dataOff, dataLen, sampleRate, maxOutSamples, channels);
}

function pcm16ToUlaw8k_(bytes, dataOff, dataLen, srcRate, maxOutSamples, channels) {
  channels = channels || 1;
  var bytesPerFrame = 2 * channels;
  var totalInFrames = Math.floor(dataLen / bytesPerFrame);
  var targetRate = 8000;
  var totalOut = Math.min(maxOutSamples, Math.floor((totalInFrames * targetRate) / srcRate));
  var out = new Array(totalOut);
  var ratio = srcRate / targetRate;

  for (var i = 0; i < totalOut; i++) {
    var startF = Math.floor(i * ratio);
    var endF = Math.min(totalInFrames, Math.max(startF + 1, Math.floor((i + 1) * ratio)));
    var sum = 0;
    var cnt = 0;
    for (var f = startF; f < endF; f++) {
      var off = dataOff + f * bytesPerFrame;
      var lo = bytes[off] & 0xFF;
      var hi = bytes[off + 1]; // signed byte -128..127
      var s16 = (hi << 8) | lo;
      sum += s16;
      cnt++;
    }
    var avgSample = (cnt > 0) ? Math.round(sum / cnt) : 0;
    out[i] = linearToUlawByte_(avgSample);
  }
  return out;
}

function linearToUlawByte_(pcm) {
  var sign = 0;
  if (pcm < 0) {
    sign = 0x80;
    pcm = -pcm;
  }
  if (pcm > 32635) pcm = 32635;
  pcm += 132;

  var exp = 7;
  for (var mask = 0x4000; (pcm & mask) === 0 && exp > 0; mask >>= 1) {
    exp--;
  }
  var mantissa = (pcm >> (exp + 3)) & 0x0F;
  var uval = (~(sign | (exp << 4) | mantissa)) & 0xFF;
  // Convert to signed byte (-128..127) for Google Apps Script Byte[]
  return (uval > 127) ? (uval - 256) : uval;
}

// ---------------------------------------------------------------------------
// Intent, Datetime & Spoken Alert Extraction
// ---------------------------------------------------------------------------
function parseIntentWithLLM_(transcript, tz, tzOffset) {
  var now = new Date();
  var nowIso = Utilities.formatDate(now, tz, "yyyy-MM-dd'T'HH:mm:ssXXX");
  var weekday = Utilities.formatDate(now, tz, "EEEE");

  var systemPrompt = [
    "You extract calendar commands from a short spoken transcript.",
    "Current local date/time: " + nowIso + " (" + weekday + ", timezone " + tz + ", offset " + tzOffset + ").",
    "Classify intent as exactly one of:",
    "- 'schedule_meeting': meetings, calls, appointments with a specific time",
    "- 'save_date': birthdays, anniversaries, deadlines, important dates",
    "- 'set_reminder': reminders, alarms, tasks to be alerted about",
    "- 'connect_bluetooth': requests to connect Bluetooth, Spotify, play music, or switch to speaker mode",
    "Rules:",
    "1. For 'connect_bluetooth', set title to 'Bluetooth Speaker', all_day to false, duration_minutes to 0, spoken_alert to '', and datetime to ''.",
    "2. Resolve relative dates ('tomorrow', 'in 3 minutes', 'tonight at 8') against current local date/time.",
    "3. Output 'datetime' as full ISO-8601 with offset " + tzOffset + " (e.g. 2026-12-17T15:30:00" + tzOffset + ").",
    "4. If 'save_date' has no time spoken, set time to 09:00:00 and 'all_day' to true.",
    "5. Keep 'title' concise (2 to 6 words, Title Case).",
    "6. Output 'spoken_alert': a short, warm spoken reminder sentence for when the alert fires (4 to 9 words, e.g. 'It is time to drink water!' or 'Please call Alex now.').",
    "7. Default 'duration_minutes' to 30 for schedule_meeting, 15 for set_reminder, 60 for save_date."
  ].join("\n");

  var geminiKey = getCfg_("GEMINI_API_KEY", "");
  if (geminiKey) {
    return parseWithGemini_(geminiKey, systemPrompt, transcript);
  }

  var groqKey = getCfg_("GROQ_API_KEY", "");
  if (groqKey) {
    return parseWithGroqLlama_(groqKey, systemPrompt, transcript);
  }

  throw new Error("Set GEMINI_API_KEY or GROQ_API_KEY in Script Properties.");
}

function parseWithGemini_(apiKey, systemPrompt, transcript) {
  var model = getCfg_("GEMINI_MODEL", "gemini-2.5-flash");
  var url = "https://generativelanguage.googleapis.com/v1beta/models/" +
    encodeURIComponent(model) + ":generateContent?key=" + encodeURIComponent(apiKey);

  var payload = {
    systemInstruction: {
      parts: [{ text: systemPrompt }]
    },
    contents: [
      {
        role: "user",
        parts: [{ text: "Transcript: \"" + transcript + "\"" }]
      }
    ],
    generationConfig: {
      temperature: 0.1,
      responseMimeType: "application/json",
      responseSchema: {
        type: "OBJECT",
        properties: {
          intent: {
            type: "STRING",
            enum: ["schedule_meeting", "save_date", "set_reminder", "connect_bluetooth"]
          },
          title: { type: "STRING" },
          spoken_alert: { type: "STRING" },
          datetime: { type: "STRING" },
          all_day: { type: "BOOLEAN" },
          duration_minutes: { type: "INTEGER" }
        },
        required: ["intent", "title", "spoken_alert", "datetime", "all_day", "duration_minutes"]
      }
    }
  };

  var resp = UrlFetchApp.fetch(url, {
    method: "post",
    contentType: "application/json",
    payload: JSON.stringify(payload),
    muteHttpExceptions: true
  });

  var code = resp.getResponseCode();
  var text = resp.getContentText();
  if (code < 200 || code >= 300) {
    throw new Error("Gemini API failed (" + code + "): " + text.substring(0, 180));
  }

  var data = JSON.parse(text);
  return JSON.parse(data.candidates[0].content.parts[0].text);
}

function parseWithGroqLlama_(groqKey, systemPrompt, transcript) {
  var model = getCfg_("GROQ_LLM_MODEL", "llama-3.3-70b-versatile");
  var payload = {
    model: model,
    temperature: 0.1,
    response_format: { type: "json_object" },
    messages: [
      {
        role: "system",
        content: systemPrompt + "\nRespond ONLY with JSON keys: intent, title, spoken_alert, datetime, all_day, duration_minutes."
      },
      {
        role: "user",
        content: "Transcript: \"" + transcript + "\""
      }
    ]
  };

  var resp = UrlFetchApp.fetch("https://api.groq.com/openai/v1/chat/completions", {
    method: "post",
    contentType: "application/json",
    headers: {
      Authorization: "Bearer " + groqKey
    },
    payload: JSON.stringify(payload),
    muteHttpExceptions: true
  });

  var code = resp.getResponseCode();
  var text = resp.getContentText();
  if (code < 200 || code >= 300) {
    throw new Error("Groq LLM failed (" + code + "): " + text.substring(0, 180));
  }

  var data = JSON.parse(text);
  return JSON.parse(data.choices[0].message.content);
}

// ---------------------------------------------------------------------------
// Google Calendar Creation & Helpers
// ---------------------------------------------------------------------------
function createCalendarEntry_(parsed, transcript, tz) {
  var calId = getCfg_("CALENDAR_ID", "primary");
  var cal = (calId === "primary")
    ? CalendarApp.getDefaultCalendar()
    : CalendarApp.getCalendarById(calId);

  if (!cal) {
    throw new Error("Target Google Calendar not found.");
  }

  var start = new Date(parsed.datetime);
  if (isNaN(start.getTime())) {
    throw new Error("Invalid datetime from LLM: " + parsed.datetime);
  }

  var durationMin = Math.max(5, Number(parsed.duration_minutes) || 30);
  var end = new Date(start.getTime() + durationMin * 60 * 1000);
  var cleanTitle = String(parsed.title).trim();
  var spokenAlert = String(parsed.spoken_alert || ("It is time for " + cleanTitle)).trim();
  var desc = [
    "Created by ESP32 Voice Assistant",
    "Intent: " + parsed.intent,
    "SpokenAlert: " + spokenAlert,
    "Spoken: \"" + transcript + "\""
  ].join("\n");

  var event;
  if (parsed.intent === "save_date" && parsed.all_day) {
    event = cal.createAllDayEvent("📌 " + cleanTitle, start, { description: desc });
    return {
      eventId: event.getId(),
      title: cleanTitle,
      spokenAlert: spokenAlert,
      displayTime: Utilities.formatDate(start, tz, "dd MMM yyyy")
    };
  }

  var prefix = (parsed.intent === "set_reminder") ? "⏰ " : "";
  event = cal.createEvent(prefix + cleanTitle, start, end, { description: desc });
  event.addPopupReminder(0);

  return {
    eventId: event.getId(),
    title: cleanTitle,
    spokenAlert: spokenAlert,
    displayTime: Utilities.formatDate(start, tz, "dd MMM hh:mm a")
  };
}

function inferIntentFromEvent_(ev) {
  var title = ev.getTitle() || "";
  var desc = ev.getDescription() || "";
  if (title.indexOf("⏰") === 0 || desc.indexOf("set_reminder") !== -1) {
    return "set_reminder";
  }
  if (title.indexOf("📌") === 0 || desc.indexOf("save_date") !== -1) {
    return "save_date";
  }
  return "schedule_meeting";
}

function extractSpokenAlert_(ev, cleanTitle, intent) {
  var desc = ev.getDescription() || "";
  var match = desc.match(/SpokenAlert:\s*(.+)/);
  if (match && match[1]) {
    return match[1].trim().substring(0, 96);
  }
  if (intent === "schedule_meeting") {
    return "You have a meeting: " + cleanTitle;
  }
  return "It is time to " + cleanTitle.toLowerCase();
}
