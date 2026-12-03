#pragma once
#include <Arduino.h>
#include <SdFat.h>

bool pullMiShareFiles(Print &log, FsVolume &volume, IPAddress server, IPAddress alternate,
                      uint16_t receiver, uint16_t task);
