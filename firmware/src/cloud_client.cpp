#include "cloud_client.h"
#include "audio_in.h"
#include "config.h"

#if __has_include("secrets.h")
  #include "secrets.h"
#else
  #include "secrets.example.h"
  #if TEST_MODE == TEST_MODE_NONE
    #warning "secrets.h not found! Copy firmware/include/secrets.example.h to firmware/include/secrets.h"
  #endif
#endif

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <string.h>

namespace {

static const char kB64Table[] =
  "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

class Base64JsonPayloadEmitter {
public:
  Base64JsonPayloadEmitter(const AudioInput& audioIn,
                           const char* secret, const char* tzOffset,
                           const char* action = nullptr)
    : _audioIn(audioIn), _wavLen(audioIn.getWavSizeBytes()) {
    if (action && action[0] != '\0') {
      _prefixLen = (size_t)snprintf(
        _prefix, sizeof(_prefix),
        "{\"secret\":\"%s\",\"action\":\"%s\",\"mime\":\"audio/wav\",\"audio_b64\":\"",
        secret, action
      );
    } else {
      _prefixLen = (size_t)snprintf(
        _prefix, sizeof(_prefix),
        "{\"secret\":\"%s\",\"tz_offset\":\"%s\",\"mime\":\"audio/wav\",\"audio_b64\":\"",
        secret, tzOffset
      );
    }
    _b64Len = ((_wavLen + 2) / 3) * 4;
    _totalLen = _prefixLen + _b64Len + 2; // + "}
  }

  size_t totalLength() const { return _totalLen; }
  bool eof() const { return _pos >= _totalLen; }

  size_t readChunk(uint8_t* dst, size_t maxLen) {
    size_t count = 0;
    while (count < maxLen && _pos < _totalLen) {
      dst[count++] = byteAt(_pos++);
    }
    return count;
  }

private:
  const AudioInput& _audioIn;
  size_t _wavLen;
  char _prefix[256];
  size_t _prefixLen = 0;
  size_t _b64Len = 0;
  size_t _totalLen = 0;
  size_t _pos = 0;

  uint8_t byteAt(size_t idx) const {
    if (idx < _prefixLen) {
      return (uint8_t)_prefix[idx];
    }
    size_t b64Idx = idx - _prefixLen;
    if (b64Idx < _b64Len) {
      size_t group = b64Idx / 4;
      size_t slot  = b64Idx % 4;
      size_t inPos = group * 3;

      uint32_t b0 = _audioIn.readWavByte(inPos);
      bool has1 = (inPos + 1) < _wavLen;
      bool has2 = (inPos + 2) < _wavLen;
      uint32_t b1 = has1 ? _audioIn.readWavByte(inPos + 1) : 0;
      uint32_t b2 = has2 ? _audioIn.readWavByte(inPos + 2) : 0;
      uint32_t triple = (b0 << 16) | (b1 << 8) | b2;

      if (slot == 0) return (uint8_t)kB64Table[(triple >> 18) & 0x3F];
      if (slot == 1) return (uint8_t)kB64Table[(triple >> 12) & 0x3F];
      if (slot == 2) return has1 ? (uint8_t)kB64Table[(triple >> 6) & 0x3F] : (uint8_t)'=';
      return has2 ? (uint8_t)kB64Table[triple & 0x3F] : (uint8_t)'=';
    }
    size_t sufIdx = b64Idx - _b64Len;
    return (sufIdx == 0) ? (uint8_t)'"' : (uint8_t)'}';
  }
};

static void copyStr(char* dst, size_t dstSize, const char* src) {
  if (!dst || dstSize == 0) return;
  if (!src) {
    dst[0] = '\0';
    return;
  }
  strncpy(dst, src, dstSize - 1);
  dst[dstSize - 1] = '\0';
}

static void configureTls(WiFiClientSecure& client) {
#if USE_INSECURE_TLS
  client.setInsecure();
#else
  client.setInsecure();
#endif
  client.setHandshakeTimeout(15);
  client.setTimeout(HTTP_TIMEOUT_MS / 1000);
}

static bool parseHttpsUrl(const char* url, String& hostOut, String& pathOut) {
  String s(url);
  if (!s.startsWith("https://")) return false;
  s.remove(0, 8);
  int slash = s.indexOf('/');
  if (slash < 0) {
    hostOut = s;
    pathOut = "/";
  } else {
    hostOut = s.substring(0, slash);
    pathOut = s.substring(slash);
  }
  return hostOut.length() > 0;
}

static bool writeAllWithRetry(WiFiClientSecure& client, const uint8_t* data, size_t len, uint32_t timeoutMs) {
  size_t sentTotal = 0;
  uint32_t lastProgressMs = millis();

  while (sentTotal < len) {
    if (!client.connected()) {
      return false;
    }
    size_t written = client.write(data + sentTotal, len - sentTotal);
    if (written > 0) {
      sentTotal += written;
      lastProgressMs = millis();
    } else {
      if ((millis() - lastProgressMs) > timeoutMs) {
        return false;
      }
      delay(10);
    }
  }
  return true;
}

static void urlEncode(const char* src, char* dst, size_t dstSize) {
  static const char hex[] = "0123456789ABCDEF";
  size_t out = 0;
  for (size_t i = 0; src && src[i] != '\0' && out + 4 < dstSize; i++) {
    unsigned char c = (unsigned char)src[i];
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
      dst[out++] = (char)c;
    } else if (c == ' ') {
      dst[out++] = '+';
    } else {
      dst[out++] = '%';
      dst[out++] = hex[(c >> 4) & 0x0F];
      dst[out++] = hex[c & 0x0F];
    }
  }
  dst[out] = '\0';
}

static int b64Val(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

static size_t decodeBase64ToTtsStore(const char* b64, AudioInput& store) {
  if (!b64) return 0;
  uint32_t accum = 0;
  int bits = 0;
  size_t outIdx = 0;

  for (size_t i = 0; b64[i] != '\0' && outIdx < AUDIO_TTS_MAX_BYTES; i++) {
    char c = b64[i];
    if (c == '=') break;
    int v = b64Val(c);
    if (v < 0) continue;
    accum = (accum << 6) | (uint32_t)v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      store.writeTtsByte(outIdx++, (uint8_t)((accum >> bits) & 0xFF));
    }
  }
  store.setTtsLength(outIdx);
  return outIdx;
}

// Shared helper to POST Base64 WAV JSON to Apps Script and follow 302 redirect
static bool postAudioJson(const AudioInput& audioIn, const char* action,
                          String& outRespBody, char* outErr, size_t errSize) {
  size_t wavLen = audioIn.getWavSizeBytes();
  if (WiFi.status() != WL_CONNECTED) {
    copyStr(outErr, errSize, "Wi-Fi disconnected");
    return false;
  }
  if (wavLen <= WAV_HEADER_SIZE) {
    copyStr(outErr, errSize, "Empty audio");
    return false;
  }

  String host, path;
  if (!parseHttpsUrl(BACKEND_WEBAPP_URL, host, path)) {
    copyStr(outErr, errSize, "Invalid HTTPS URL");
    return false;
  }

  Serial.printf("[Cloud] Free heap before TLS POST: %lu (maxBlock=%lu)\n",
                (unsigned long)ESP.getFreeHeap(),
                (unsigned long)ESP.getMaxAllocHeap());

  Base64JsonPayloadEmitter payload(audioIn, BACKEND_SECRET, TZ_OFFSET_ISO, action);
  Serial.printf("[Cloud] Streaming %u bytes JSON (%u bytes WAV)...\n",
                (unsigned)payload.totalLength(), (unsigned)wavLen);

  int statusCode = -1;
  String locationUrl;
  outRespBody = "";

  {
    WiFiClientSecure client;
    configureTls(client);

    if (!client.connect(host.c_str(), 443)) {
      char errBuf[96] = {0};
      client.lastError(errBuf, sizeof(errBuf));
      Serial.printf("[Cloud] TLS connect failed: %s\n", errBuf);
      copyStr(outErr, errSize, "TLS connect failed");
      return false;
    }

    String hdr;
    hdr.reserve(256);
    hdr += "POST " + path + " HTTP/1.1\r\n";
    hdr += "Host: " + host + "\r\n";
    hdr += "User-Agent: ESP32-VoiceAssistant/1.0\r\n";
    hdr += "Content-Type: application/json\r\n";
    hdr += "Content-Length: " + String((unsigned long)payload.totalLength()) + "\r\n";
    hdr += "Connection: close\r\n\r\n";

    if (!writeAllWithRetry(client, (const uint8_t*)hdr.c_str(), hdr.length(), 5000)) {
      client.stop();
      copyStr(outErr, errSize, "Send headers failed");
      return false;
    }

    uint8_t chunk[1024];
    while (!payload.eof()) {
      size_t n = payload.readChunk(chunk, sizeof(chunk));
      if (!writeAllWithRetry(client, chunk, n, 10000)) {
        client.stop();
        copyStr(outErr, errSize, "Upload timed out");
        return false;
      }
    }

    uint32_t waitStart = millis();
    while (client.connected() && !client.available()) {
      if ((millis() - waitStart) > HTTP_TIMEOUT_MS) {
        client.stop();
        copyStr(outErr, errSize, "Server timeout");
        return false;
      }
      delay(10);
    }

    String statusLine = client.readStringUntil('\n');
    statusLine.trim();
    int sp1 = statusLine.indexOf(' ');
    if (sp1 > 0) {
      statusCode = statusLine.substring(sp1 + 1).toInt();
    }

    while (client.connected() || client.available()) {
      String line = client.readStringUntil('\n');
      if (line == "\r" || line.length() == 0) break;
      line.trim();
      String lower = line;
      lower.toLowerCase();
      if (lower.startsWith("location:")) {
        locationUrl = line.substring(9);
        locationUrl.trim();
      }
    }

    if (statusCode >= 200 && statusCode < 300) {
      while (client.connected() || client.available()) {
        if (client.available()) {
          outRespBody += (char)client.read();
        } else {
          delay(5);
        }
      }
    }
    client.stop();
  }

  if ((statusCode == 301 || statusCode == 302 || statusCode == 303 ||
       statusCode == 307 || statusCode == 308) && locationUrl.length() > 0) {
    WiFiClientSecure client2;
    configureTls(client2);

    HTTPClient http2;
    http2.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    http2.setTimeout(HTTP_TIMEOUT_MS);

    if (!http2.begin(client2, locationUrl)) {
      copyStr(outErr, errSize, "Redirect begin failed");
      return false;
    }

    statusCode = http2.GET();
    outRespBody = http2.getString();
    http2.end();
    client2.stop();
  }

  Serial.printf("[Cloud] Final status=%d, body=%s\n", statusCode, outRespBody.c_str());

  if (statusCode < 200 || statusCode >= 300) {
    snprintf(outErr, errSize, "HTTP %d", statusCode);
    return false;
  }
  return true;
}

} // namespace

bool CloudClient::uploadVoiceCommand(const AudioInput& audioIn, CommandResult& out) {
  out = CommandResult{};
  String respBody;
  if (!postAudioJson(audioIn, nullptr, respBody, out.error, sizeof(out.error))) {
    return false;
  }

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, respBody);
  if (err) {
    copyStr(out.error, sizeof(out.error), "Bad JSON response");
    return false;
  }

  out.ok = doc["ok"] | false;
  copyStr(out.transcript, sizeof(out.transcript), doc["transcript"] | "");
  copyStr(out.intent, sizeof(out.intent), doc["intent"] | "");
  copyStr(out.title, sizeof(out.title), doc["title"] | "");
  copyStr(out.spokenAlert, sizeof(out.spokenAlert), doc["spoken_alert"] | "");
  copyStr(out.displayTime, sizeof(out.displayTime), doc["display_time"] | "");
  copyStr(out.eventId, sizeof(out.eventId), doc["event_id"] | "");
  copyStr(out.error, sizeof(out.error), doc["error"] | "Unknown error");

  return out.ok;
}

bool CloudClient::pollReminders(PollResult& out) {
  out = PollResult{};
  if (WiFi.status() != WL_CONNECTED) {
    copyStr(out.error, sizeof(out.error), "Wi-Fi disconnected");
    return false;
  }

  WiFiClientSecure client;
  configureTls(client);

  HTTPClient http;
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(HTTP_TIMEOUT_MS);

  char url[320];
  snprintf(url, sizeof(url), "%s?secret=%s", BACKEND_WEBAPP_URL, BACKEND_SECRET);

  if (!http.begin(client, url)) {
    copyStr(out.error, sizeof(out.error), "HTTP begin failed");
    return false;
  }

  int httpCode = http.GET();
  String respBody = http.getString();
  http.end();
  client.stop();

  if (httpCode < 200 || httpCode >= 300) {
    snprintf(out.error, sizeof(out.error), "Poll HTTP %d", httpCode);
    return false;
  }

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, respBody);
  if (err) {
    copyStr(out.error, sizeof(out.error), "Poll JSON error");
    return false;
  }

  out.ok = doc["ok"] | false;
  if (!out.ok) {
    copyStr(out.error, sizeof(out.error), doc["error"] | "Backend error");
    return false;
  }

  JsonArray dueArr = doc["due"].as<JsonArray>();
  for (JsonObject item : dueArr) {
    if (out.dueCount >= 3) break;
    ReminderItem& dst = out.due[out.dueCount++];
    copyStr(dst.id, sizeof(dst.id), item["id"] | "");
    copyStr(dst.title, sizeof(dst.title), item["title"] | "Reminder");
    copyStr(dst.spokenAlert, sizeof(dst.spokenAlert), item["spoken_alert"] | "");
    copyStr(dst.timeStr, sizeof(dst.timeStr), item["time"] | "");
    copyStr(dst.intent, sizeof(dst.intent), item["intent"] | "set_reminder");
  }

  if (doc["next"].is<JsonObject>()) {
    JsonObject nextObj = doc["next"].as<JsonObject>();
    out.hasNext = true;
    copyStr(out.next.id, sizeof(out.next.id), nextObj["id"] | "");
    copyStr(out.next.title, sizeof(out.next.title), nextObj["title"] | "");
    copyStr(out.next.timeStr, sizeof(out.next.timeStr), nextObj["time"] | "");
    copyStr(out.next.intent, sizeof(out.next.intent), nextObj["intent"] | "");
  }

  return true;
}

bool CloudClient::fetchReminderTts(const char* phrase, AudioInput& audioStore) {
  audioStore.setTtsLength(0);
  if (WiFi.status() != WL_CONNECTED || !phrase || !phrase[0]) {
    return false;
  }

  char encoded[256];
  urlEncode(phrase, encoded, sizeof(encoded));

  char url[512];
  snprintf(url, sizeof(url), "%s?secret=%s&tts=%s",
           BACKEND_WEBAPP_URL, BACKEND_SECRET, encoded);

  WiFiClientSecure client;
  configureTls(client);

  HTTPClient http;
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(HTTP_TIMEOUT_MS);

  if (!http.begin(client, url)) {
    return false;
  }

  Serial.printf("[TTS] Fetching voice for: \"%s\"\n", phrase);
  int httpCode = http.GET();
  String respBody = http.getString();
  http.end();
  client.stop();

  if (httpCode < 200 || httpCode >= 300 || respBody.length() == 0) {
    Serial.printf("[TTS] HTTP %d\n", httpCode);
    return false;
  }

  // Parse in-situ using mutable buffer to avoid duplicating the ~32 KB Base64 string
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, &respBody[0], respBody.length());
  if (err || !(doc["ok"] | false)) {
    Serial.printf("[TTS] Parse/API error: %s\n", doc["error"] | err.c_str());
    return false;
  }

  const char* b64 = doc["audio_b64"] | "";
  size_t decoded = decodeBase64ToTtsStore(b64, audioStore);
  Serial.printf("[TTS] Cached %u bytes u-law audio (%.2fs)\n",
                (unsigned)decoded, (float)decoded / 8000.0f);
  return decoded > 0;
}

bool CloudClient::checkAckVoice(const AudioInput& audioIn, bool& outAck,
                                char* outTranscript, size_t maxTranscriptLen) {
  outAck = false;
  if (outTranscript && maxTranscriptLen > 0) outTranscript[0] = '\0';

  char errBuf[64] = {0};
  String respBody;
  if (!postAudioJson(audioIn, "check_ack", respBody, errBuf, sizeof(errBuf))) {
    Serial.printf("[Ack] Upload error: %s\n", errBuf);
    return false;
  }

  JsonDocument doc;
  if (deserializeJson(doc, respBody)) {
    return false;
  }

  if (!(doc["ok"] | false)) return false;
  outAck = doc["ack"] | false;
  copyStr(outTranscript, maxTranscriptLen, doc["transcript"] | "");
  return true;
}
