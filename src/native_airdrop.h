#pragma once

#include <Arduino.h>
#include <SdFat.h>

bool startNativeAirDrop(Print &log, FsVolume &storage);

/* The radio half, split out so a scheduler can hand the 2.4 GHz radio to something else
   and take it back: AWDL and the BLE stack cannot both be resident, and the phone hot-spot
   MiShare joins cannot coexist with AWDL at all. start is idempotent; stop is safe when the
   radio is already down. Both are safe to call from any task except the frame task. */
bool startAirDropRadio();
/* Returns true only when the link is really down and its memory is really back. A false
   means awdl_end() refused (a task did not answer in a second) and NOTHING was freed --
   starting the BLE controller on top of that will run out of internal RAM, so a scheduler
   must not. */
bool stopAirDropRadio();
bool nativeAirDropRadioOn();

/* Drives the badge's screen from the AirDrop public status. Call it from loop(); it
   self-limits to five polls a second and only repaints when something changed. */
void pollNativeAirDropDisplay();
