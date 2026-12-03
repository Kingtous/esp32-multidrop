#pragma once
#include <Arduino.h>

enum class Screen { Usb, Ejected, Discovery, Offer, Connecting, Receive, Complete, Error, Wlan };
void initDisplay();
void showScreen(Screen screen, const char *detail);
void showUsbActivity(uint32_t writtenBytes, uint32_t bytesPerSecond);
void showReceiveProgress(uint64_t received, uint64_t expected);
void showWlanAccess(const char *address, uint16_t port, const char *code);
