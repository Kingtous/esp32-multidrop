#pragma once

#include <Arduino.h>
#include <SdFat.h>

// The mode task owns radio bring-up and teardown. BOOT only changes the selected mode.
void startModeManager(Print &log, FsVolume &volume);
void pollModeButton();

/* For the display only: which radio the badge is currently listening with. */
enum class RadioMode { Down, AirDrop, MiShare };
RadioMode currentRadioMode();
