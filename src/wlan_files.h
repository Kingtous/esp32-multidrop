#pragma once

#include <Arduino.h>
#include <SdFat.h>

bool startWlanFiles(FsVolume &files, FsBlockDevice &storage, Print &log, bool usbNetwork = false);
void resumeWlanFiles();
void applyWlanSettings();
void showUsbFileAccess();
void pauseWlanFiles();
void pollWlanFiles();
