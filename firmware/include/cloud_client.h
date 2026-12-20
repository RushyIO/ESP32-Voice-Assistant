#pragma once

#include <Arduino.h>

struct CommandResult {
  bool ok = false;
  char transcript[128] = {0};
  char intent[24] = {0};
  char title[64] = {0};
  char spokenAlert[96] = {0};
  char displayTime[32] = {0};
  char eventId[80] = {0};
  char error[80] = {0};
};

struct ReminderItem {
  char id[80] = {0};
  char title[52] = {0};
  char spokenAlert[96] = {0};
  char timeStr[24] = {0};
  char intent[24] = {0};
};

struct PollResult {
  bool ok = false;
  uint8_t dueCount = 0;
  ReminderItem due[3];
  bool hasNext = false;
  ReminderItem next;
  char error[64] = {0};
};

class AudioInput;

class CloudClient {
public:
  // Uploads WAV audio (Base64-streamed inside JSON) to the Apps Script backend
  bool uploadVoiceCommand(const AudioInput& audioIn, CommandResult& out);

  // Polls Apps Script GET endpoint for due reminders & next upcoming event
  bool pollReminders(PollResult& out);

  // Fetches 8 kHz G.711 u-law TTS audio for a spoken reminder into AudioInput chunks 0..2
  bool fetchReminderTts(const char* phrase, AudioInput& audioStore);

  // Uploads a short reply WAV from chunks 3..7 and checks if user said "OK"
  bool checkAckVoice(const AudioInput& audioIn, bool& outAck, char* outTranscript, size_t maxTranscriptLen);
};
