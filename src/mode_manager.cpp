#include "mode_manager.h"

/* Only the combined build has an AirDrop radio to schedule. Every other environment
   compiles this file to nothing -- its build filter is "all sources minus
   native_airdrop.cpp", and without this guard this translation unit would reference
   startAirDropRadio()/ad_stats_read() in a build that has neither. */
#ifdef MULTIDROP_NATIVE_AIRDROP

#include "display.h"
#include "mi_share.h"
#include "native_airdrop.h"

#include <ESP32Drop.h>        /* AdStatus / ad_stats_read: the "is a transfer running" test */
#include <BLEDevice.h>
#include <WiFi.h>
#include <atomic>

namespace {
/* THE CYCLE, and why these two numbers.
 *
 * AWDL_WINDOW carries AirDrop. Discovery is not instant: the gauge needs a few seconds of
 * sync frames before our transmissions land in the peer's channel-6 slots, and a sender
 * that already knows us re-resolves in one mDNS exchange. 30 s is long enough to be
 * discovered and to finish a small transfer, short enough that the phone is not kept
 * waiting to be seen by MiShare.
 *
 * BLE_WINDOW carries MiShare discovery. A Xiaomi phone re-advertises its offer for 20 s
 * after the user taps share, at roughly the same interval, so 12 s catches a tap made
 * during the window and a good part of one made just before it. It is also the time
 * Bluedroid is resident, which is the time AirDrop is not.
 *
 * A transfer extends its own window: `rx_active` from ad_stats_read() pushes the deadline
 * out, because cutting AWDL during an upload turns a slow transfer into a failed one. This
 * is the one place the cycle is allowed to slip, and it slips in the direction that
 * preserves user-visible work. */
constexpr uint32_t AirdropWindowMs = 25000;
constexpr uint32_t MishareWindowMs = 15000;
/* After a transfer ends the sender may still be draining; do not hand the radio away the
   instant rx_active drops. */
constexpr uint32_t TransferSettleMs = 2000;

Print *outLog = nullptr;
FsVolume *card = nullptr;
std::atomic<uint8_t> mode{static_cast<uint8_t>(RadioMode::Down)};

/* THE ORDER: AirDrop first, then MiShare, then round again.
 *
 * AirDrop leads because it is what the badge is for and because the BLE-at-boot constraint
 * is already satisfied by the probe in run() -- the controller has been initialised and
 * torn down once before any Wi-Fi stack existed, which is the only requirement Bluedroid
 * actually imposes. Leading with AirDrop also makes a failed teardown self-correcting: a
 * teardown that does not release returns early, the loop starts again, and the next turn is
 * another AirDrop window rather than a BLE window running out of memory. */
void radioCycle() {
    /* ---- AirDrop window ---- */
    mode.store(static_cast<uint8_t>(RadioMode::AirDrop));
    showScreen(Screen::Discovery, "Listening: AirDrop");
    if (!startAirDropRadio()) {
        outLog->println("Mode: AirDrop radio failed to start; retrying");
        delay(3000);
        mode.store(static_cast<uint8_t>(RadioMode::Down));
        return;
    }
    uint32_t deadline = millis() + AirdropWindowMs;
    for (;;) {
        delay(200);
        AdStatus status{};
        ad_stats_read(&status);
        if (status.rx_active) {
            deadline = millis() + TransferSettleMs;   /* never cut a live transfer */
        } else if ((int32_t)(millis() - deadline) >= 0) {
            break;
        }
    }
    if (!stopAirDropRadio()) {
        /* awdl_end() refused: nothing was freed, so a BLE window now would run out of
           internal RAM. Come straight back to AirDrop and try the teardown again. */
        outLog->println("Mode: AWDL did not release; skipping the MiShare window");
        mode.store(static_cast<uint8_t>(RadioMode::Down));
        delay(1000);
        return;
    }

    /* ---- MiShare window: BLE + (on an offer) the phone hot-spot ---- */
    mode.store(static_cast<uint8_t>(RadioMode::MiShare));
    showScreen(Screen::Discovery, "Listening: MiShare");
    startMiShareDiscovery(*outLog);
    bool offer = false;
    const uint32_t t0 = millis();
    while (millis() - t0 < MishareWindowMs) {
        if (pollMiShareDiscovery(*outLog, false)) {
            offer = true;
            break;
        }
        delay(100);
    }
    if (offer) {
        /* Blocking: scan, associate, HTTPS download, back to discovery. The web page keeps
           serving throughout -- it is on USB, not on this radio. */
        receiveMiShare(*outLog, *card);
    }
    /* BLE OUT BEFORE AWDL IN, with no overlap: the two cannot both be resident, and the
       order is not a preference -- releasing after Wi-Fi has started leaves the
       controller's memory unavailable for the rest of the run.
     *
     * deinit(FALSE), and that argument is the whole cycle. deinit(true) calls
     * esp_bt_controller_mem_release(), which the ESP-IDF documents as making the
     * controller unusable until the chip reboots -- one MiShare window per boot, ever.
     * deinit(false) tears the host and the controller down and hands back the blocks they
     * allocated, while leaving the small permanently-reserved BT arena in place; that is
     * the same trade the library's own BLEAdvMin makes when it cycles against AWDL, and
     * the ~26 KB it costs is why the AirDrop window above is sized the way it is. */
    BLEDevice::getAdvertising()->stop();
    BLEDevice::getScan()->stop();
    BLEDevice::deinit(false);
    /* And the Wi-Fi driver the hot-spot used: Arduino's mode(OFF) is what calls
       esp_wifi_deinit() and clears its own bookkeeping, so the raw esp_wifi_init() in
       awdl_begin() does not come back ESP_ERR_INVALID_STATE. */
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    mode.store(static_cast<uint8_t>(RadioMode::Down));
}

void run(void *) {
    /* NO BLE PROBE AT BOOT. One was tried, on the theory that Bluedroid must come up
       before any Wi-Fi stack fragments the internal arena. It cannot afford to: deinit()
       WITHOUT releasing keeps the controller's ~30 KB permanently reserved (deinit(true)
       would make the controller unusable until a reboot), and that reservation is enough
       that the AirDrop listener's 32 KB contiguous stack no longer fits -- measured,
       `largest=17396` against a 32768-byte request, so the radio never came up at all.
       The controller is initialised inside each MiShare window instead, after awdl_end()
       has handed the radio's memory back; that is the same state the first AWDL start
       would have seen, which is all the "before Wi-Fi" constraint was ever about. */
    outLog->println("Mode: radio scheduler started (AirDrop <-> MiShare)");
    for (;;) {
        radioCycle();
    }
}
}  // namespace

void startModeManager(Print &logIn, FsVolume &volume) {
    outLog = &logIn;
    card = &volume;
    if (xTaskCreatePinnedToCore(run, "mode", 8192, nullptr, tskIDLE_PRIORITY + 1, nullptr,
                                0) != pdPASS) {
        outLog->println("Mode: cannot start the radio scheduler");
    }
}

RadioMode currentRadioMode() { return static_cast<RadioMode>(mode.load()); }

#endif  /* MULTIDROP_NATIVE_AIRDROP */
