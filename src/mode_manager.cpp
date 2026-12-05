#ifdef MULTIDROP_NATIVE_AIRDROP
#include "mode_manager.h"

#include "display.h"
#include "mi_share.h"
#include "native_airdrop.h"

#include <ESP32Drop.h>
#include <WiFi.h>
#include <atomic>
#include <esp_system.h>

namespace {
constexpr uint8_t BootPin = 0;
constexpr uint32_t DebounceMs = 30;
constexpr uint32_t TransferSettleMs = 2000;
Print *outLog;
FsVolume *card;
bool buttonEnabled;
int buttonSample = HIGH;
int buttonStable = HIGH;
uint32_t sampleAt;
std::atomic<RadioMode> selected{RadioMode::AirDrop};
std::atomic<RadioMode> mode{RadioMode::Down};

void listenAirDrop() {
    if (!startAirDropRadio()) {
        showScreen(Screen::Error, "AirDrop startup failed");
        outLog->println("Mode: AirDrop failed to start");
        delay(1000);
        return;
    }
    mode.store(RadioMode::AirDrop);
    showScreen(Screen::Discovery, "Listening: AirDrop");

    uint32_t lastTransfer = millis() - TransferSettleMs;
    for (;;) {
        AdStatus status{};
        ad_stats_read(&status);
        if (status.rx_active || status.upload_active) {
            lastTransfer = millis();
        } else if (selected.load() != RadioMode::AirDrop &&
                   millis() - lastTransfer >= TransferSettleMs) {
            break;
        }
        delay(100);
    }
    // Never start BLE while the previous listener or its netif still owns the radio.
    while (!stopAirDropRadio()) {
        outLog->println("Mode: waiting for AirDrop to release the radio");
        delay(500);
    }
    mode.store(RadioMode::Down);
}

void listenMiShare() {
    mode.store(RadioMode::MiShare);
    outLog->printf("Mode: MiShare entry, boot reset reason=%d\r\n", int(esp_reset_reason()));
    showScreen(Screen::Discovery, "Listening: MiShare");
    startMiShareDiscovery(*outLog);
    uint32_t lastDiscoveryStartAt = millis();
    while (selected.load() == RadioMode::MiShare) {
        if (millis() - lastDiscoveryStartAt >= 2000) {
            startMiShareDiscovery(*outLog);
            lastDiscoveryStartAt = millis();
        }
        if (pollMiShareDiscovery(*outLog, false)) {
            receiveMiShare(*outLog, *card);
            if (selected.load() == RadioMode::MiShare) {
                showScreen(Screen::Discovery, "Listening: MiShare");
            }
        }
        delay(100);
    }
    stopMiShareDiscovery();
    WiFi.mode(WIFI_OFF);
    mode.store(RadioMode::Down);
}

void run(void *) {
    outLog->println("Mode: short-press BOOT to switch AirDrop / MiShare");
    for (;;) {
        if (selected.load() == RadioMode::AirDrop) {
            listenAirDrop();
        } else {
            listenMiShare();
        }
    }
}
}  // namespace

void startModeManager(Print &logIn, FsVolume &volume) {
    outLog = &logIn;
    card = &volume;
    pinMode(BootPin, INPUT_PULLUP);
    buttonSample = buttonStable = digitalRead(BootPin);
    sampleAt = millis();
    buttonEnabled = xTaskCreatePinnedToCore(run, "mode", 8192, nullptr,
                                          tskIDLE_PRIORITY + 1, nullptr, 0) == pdPASS;
    if (!buttonEnabled) {
        outLog->println("Mode: cannot start the radio scheduler");
    }
}

void pollModeButton() {
    if (!buttonEnabled) {
        return;
    }
    const int level = digitalRead(BootPin);
    const uint32_t now = millis();
    if (level != buttonSample) {
        buttonSample = level;
        sampleAt = now;
        return;
    }
    if (level == buttonStable || now - sampleAt < DebounceMs) {
        return;
    }
    buttonStable = level;
    if (level == LOW) {
        const RadioMode next = selected.load() == RadioMode::AirDrop
                                   ? RadioMode::MiShare : RadioMode::AirDrop;
        selected.store(next);
        outLog->printf("Mode: BOOT requested %s\r\n",
                       next == RadioMode::AirDrop ? "AirDrop" : "MiShare");
    }
}

RadioMode currentRadioMode() { return mode.load(); }

#endif
