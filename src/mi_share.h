#pragma once
#include <Arduino.h>
#include <SdFat.h>

void startMiShareDiscovery(Print &log);
void stopMiShareDiscovery();
bool pollMiShareDiscovery(Print &log, bool usbOwnsCard);
void receiveMiShare(Print &log, FsBlockDevice &storage);
void receiveMiShare(Print &log, FsVolume &volume);
