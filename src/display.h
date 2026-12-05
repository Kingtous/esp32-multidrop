#pragma once
#include <Arduino.h>

enum class Screen { Usb, Ejected, Discovery, Offer, Connecting, Receive, Complete, Error, Wlan };
void initDisplay();
void showScreen(Screen screen, const char *detail);
void showUsbActivity(uint32_t writtenBytes, uint32_t bytesPerSecond);
void showReceiveProgress(uint64_t received, uint64_t expected);
/* AirDrop progress. `received` is body bytes, `total` is the file size the sender
   declared (0 when it did not), so a bar against `total` reads low until the end --
   the body is the compressed archive. With no total there is nothing honest to fill a
   bar with, so the bar shows activity rather than progress. */
void showAirDropProgress(uint32_t received, uint32_t total);
void showWlanAccess(const char *address, uint16_t port, const char *code);
