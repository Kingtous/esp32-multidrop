#pragma once

#include <Arduino.h>

constexpr char UsbNetworkAddress[] = "192.168.77.1";
bool startUsbNetwork(Print &log);
