#pragma once

#include <Arduino.h>
#include <SdFat.h>

/* WHICH RADIO THE BADGE IS LISTENING WITH.
 *
 * There is no mode in which both are listening, and that is physics rather than a missing
 * feature: AWDL takes the Wi-Fi driver exclusively (awdl_begin() -> esp_wifi_init +
 * promiscuous, awdl_end() -> esp_wifi_deinit), and the BLE controller plus AWDL plus
 * mbedTLS together leave about 2.9 KB of internal RAM on this part. MiShare additionally
 * needs the same radio to associate with the phone's hot-spot.
 *
 * So they take turns. This module owns that turn: it is the only caller of
 * startAirDropRadio()/stopAirDropRadio() and of the MiShare discovery pair, which is what
 * keeps a teardown from racing a bring-up. USB is not part of the cycle -- the NCM netif is
 * a USB gadget, so the file page keeps serving in both windows. */
void startModeManager(Print &log, FsVolume &volume);

/* For the display only: which radio the badge is currently listening with. */
enum class RadioMode { Down, AirDrop, MiShare };
RadioMode currentRadioMode();
