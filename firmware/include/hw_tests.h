#pragma once

#include "audio_in.h"
#include "audio_out.h"
#include "oled_ui.h"

// Phase 1 hardware verification test runners (selected via TEST_MODE)
void runOledHardwareTest(OledUI& oled);
void runSpeakerHardwareTest(AudioOutput& audioOut, OledUI& oled);
void runMicHardwareTest(AudioInput& audioIn, OledUI& oled);
