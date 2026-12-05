#include "usb_network.h"
#include "wlan_files.h"
#include "display.h"
#include "mi_share.h"
#include <Arduino.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <USB.h>
#include <USBMSC.h>
#ifdef MULTIDROP_USB_NCM
#include <WiFi.h>
#endif
#include <driver/sdmmc_host.h>
#include <esp_attr.h>
#include <esp_system.h>
#include <sdmmc_cmd.h>
#ifdef MULTIDROP_NATIVE_AIRDROP
#include "mode_manager.h"
#include "native_airdrop.h"
#endif

namespace {
constexpr uint16_t SectorSize = 512;
#if !defined(MULTIDROP_USB_NCM) && !defined(MULTIDROP_NATIVE_AIRDROP)
USBMSC disk;
#endif
USBCDC console;
sdmmc_card_t card;
constexpr size_t SectorsPerBatch = 8;
DMA_ATTR uint8_t sector[SectorsPerBatch * SectorSize];

enum class MediaOwner { Usb, Ejected, Receiver };
std::atomic<MediaOwner> mediaOwner{MediaOwner::Usb};
std::atomic<uint32_t> usbWritten{0};

class CardBlocks : public FsBlockDevice {
public:
    static int32_t transfer(uint32_t lba, uint32_t offset, uint8_t *buffer,
                            uint32_t length, bool write);

    Sector_t sectorCount() override { return card.csd.capacity; }
    bool isBusy() override { return false; }
    bool syncDevice() override { return true; }
    bool readSector(Sector_t lba, uint8_t *data) override { return readSectors(lba, data, 1); }
    bool writeSector(Sector_t lba, const uint8_t *data) override { return writeSectors(lba, data, 1); }
    bool readSectors(Sector_t lba, uint8_t *data, size_t count) override {
        return transfer(lba, 0, data, count * SectorSize, false) >= 0;
    }
    bool writeSectors(Sector_t lba, const uint8_t *data, size_t count) override {
        return transfer(lba, 0, const_cast<uint8_t *>(data), count * SectorSize, true) >= 0;
    }
};

CardBlocks storage;
FsVolume wlanVolume;
bool wlanMode;
#if defined(MULTIDROP_USB_NCM) && !defined(MULTIDROP_NATIVE_AIRDROP)
TaskHandle_t miShareWorker;
std::atomic<bool> miShareBusy{false};

void runMiShare(void *) {
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (WiFi.getMode() != WIFI_OFF) {
            WiFi.setAutoReconnect(false);
            WiFi.disconnect(true);
        }
        receiveMiShare(console, wlanVolume);
        resumeWlanFiles();
        showUsbFileAccess();
        miShareBusy.store(false);
    }
}
#endif

// TinyUSB may split a single sector across callbacks.
int32_t CardBlocks::transfer(uint32_t lba, uint32_t offset, uint8_t *buffer,
                 uint32_t length, bool write) {
    const uint64_t start = uint64_t(lba) * SectorSize + offset;
    if (start + length > uint64_t(card.csd.capacity) * SectorSize) {
        return -1;
    }
    for (uint32_t done = 0; done < length;) {
        const uint64_t position = start + done;
        const size_t block = position / SectorSize;
        const size_t within = position % SectorSize;
        const size_t remaining = length - done;
        const size_t blocks = within == 0
            ? std::min(remaining / SectorSize, SectorsPerBatch) : 0;
        const size_t count = blocks ? blocks * SectorSize
                                    : std::min<size_t>(remaining, SectorSize - within);
        const size_t ioBlocks = blocks ? blocks : 1;

        if ((!write || !blocks) &&
            sdmmc_read_sectors(&card, sector, block, ioBlocks) != ESP_OK) {
            return -1;
        }
        if (write) {
            memcpy(sector + within, buffer + done, count);
            if (sdmmc_write_sectors(&card, sector, block, ioBlocks) != ESP_OK) {
                return -1;
            }
        } else {
            memcpy(buffer + done, sector + within, count);
        }
        done += count;
    }
    return length;
}

esp_err_t initCard() {
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.max_freq_khz = SDMMC_FREQ_DEFAULT;
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 1;
    slot.clk = GPIO_NUM_36;
    slot.cmd = GPIO_NUM_35;
    slot.d0 = GPIO_NUM_37;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    esp_err_t result = sdmmc_host_init();
    if (result != ESP_OK) {
        return result;
    }
    result = sdmmc_host_init_slot(host.slot, &slot);
    if (result == ESP_OK) {
        result = sdmmc_card_init(&host, &card);
        if (result == ESP_OK && card.csd.sector_size == SectorSize) {
            return ESP_OK;
        }
    }
    sdmmc_host_deinit();
    return result == ESP_OK ? ESP_ERR_NOT_SUPPORTED : result;
}

esp_err_t cardStatus;
esp_reset_reason_t bootReason;

const char *resetReasonName(esp_reset_reason_t reason) {
    switch (reason) {
        case ESP_RST_POWERON: return "power-on";
        case ESP_RST_EXT: return "external";
        case ESP_RST_SW: return "software";
        case ESP_RST_PANIC: return "panic";
        case ESP_RST_INT_WDT: return "interrupt watchdog";
        case ESP_RST_TASK_WDT: return "task watchdog";
        case ESP_RST_WDT: return "watchdog";
        case ESP_RST_DEEPSLEEP: return "deep sleep";
        case ESP_RST_BROWNOUT: return "brownout";
        case ESP_RST_SDIO: return "SDIO";
        default: return "unknown";
    }
}
}

#ifdef MULTIDROP_NATIVE_AIRDROP
void setup() {
    console.begin(115200);
    USB.productName("MultiDrop AirDrop");
    const esp_err_t status = initCard();
    initDisplay();
    const bool ncmReady = startUsbNetwork(console);
    const bool usbReady = USB.begin();
    wlanMode = status == ESP_OK && ncmReady && usbReady &&
               startWlanFiles(wlanVolume, storage, console, true);
    if (!wlanMode) {
        showScreen(Screen::Error, status == ESP_OK ? "USB network failed" : "Cannot mount microSD");
        return;
    }
    if (!startNativeAirDrop(console, wlanVolume)) {
        console.println("AirDrop: receiver startup failed");
    } else {
        /* The AirDrop receiver and the Xiaomi MiShare flow share one radio and cannot both
           be resident; the scheduler decides whose turn it is and the USB file page keeps
           serving either way. */
        startModeManager(console, wlanVolume);
    }
}

void loop() {
    pollModeButton();
    if (wlanMode) {
        applyWlanSettings();
    }
    pollNativeAirDropDisplay();
    delay(10);
}
#else
void setup() {
    console.begin(115200);
    bootReason = esp_reset_reason();
    delay(500);
    console.printf("\r\nMultiDrop boot: reset=%d (%s), heap=%u\r\n",
                   int(bootReason), resetReasonName(bootReason),
                   unsigned(esp_get_free_heap_size()));
    cardStatus = initCard();
    initDisplay();
#ifdef MULTIDROP_USB_NCM
    USB.productName("MultiDrop USB Network");
    const bool ncmReady = startUsbNetwork(console);
    const bool usbReady = USB.begin();
    const bool usbNetwork = ncmReady && usbReady;
    wlanMode = usbNetwork && cardStatus == ESP_OK &&
               startWlanFiles(wlanVolume, storage, console, true);
    if (!wlanMode) {
        showScreen(Screen::Error, usbNetwork ? "Cannot mount microSD" : "USB network failed");
    } else {
        if (xTaskCreatePinnedToCore(runMiShare, "mishare", 16384, nullptr,
                                    tskIDLE_PRIORITY + 1, &miShareWorker,
                                    xPortGetCoreID()) == pdPASS) {
            startMiShareDiscovery(console);
        } else {
            console.println("MiShare: cannot start receiver task");
        }
    }
#else
    wlanMode = cardStatus == ESP_OK && startWlanFiles(wlanVolume, storage, console);
    if (wlanMode) {
        mediaOwner.store(MediaOwner::Receiver);
    }
    if (cardStatus == ESP_OK) {
        disk.vendorID("ESP32");
        disk.productID("microSD");
        disk.productRevision("1.0");
        disk.onRead([](uint32_t lba, uint32_t offset, void *data, uint32_t size) {
            return CardBlocks::transfer(lba, offset, static_cast<uint8_t *>(data), size, false);
        });
        disk.onWrite([](uint32_t lba, uint32_t offset, uint8_t *data, uint32_t size) {
            const int32_t written = CardBlocks::transfer(lba, offset, data, size, true);
            if (written > 0) {
                usbWritten.fetch_add(written, std::memory_order_relaxed);
            }
            return written;
        });
        disk.onStartStop([](uint8_t, bool start, bool loadEject) {
            if (loadEject) {
                if (mediaOwner.load() == MediaOwner::Receiver) {
                    return false;
                }
                if (!start) {
                    disk.mediaPresent(false);
                    auto expected = MediaOwner::Usb;
                    mediaOwner.compare_exchange_strong(expected, MediaOwner::Ejected);
                } else {
                    auto expected = MediaOwner::Ejected;
                    if (mediaOwner.compare_exchange_strong(expected, MediaOwner::Usb)) {
                        disk.mediaPresent(true);
                    }
                }
            }
            return true;
        });
        if (!disk.begin(card.csd.capacity, SectorSize)) {
            cardStatus = ESP_FAIL;
        }
        disk.mediaPresent(cardStatus == ESP_OK && !wlanMode);
    }
    USB.productName("ESP32 MultiDrop");
    USB.begin();
    if (!wlanMode) {
        showScreen(cardStatus == ESP_OK ? Screen::Usb : Screen::Error,
                   cardStatus == ESP_OK ? "microSD ready" : esp_err_to_name(cardStatus));
    }
    if (cardStatus == ESP_OK) {
        startMiShareDiscovery(console);
    }
#endif
}

void loop() {
#ifdef MULTIDROP_USB_NCM
    if (wlanMode && !miShareBusy.load()) {
        applyWlanSettings();
        if (miShareWorker && pollMiShareDiscovery(console, false)) {
            miShareBusy.store(true);
            xTaskNotifyGive(miShareWorker);
        }
    }
    delay(20);
#else
    if (wlanMode) {
        while (console.available()) {
            if (console.read() == 'u') {
                pauseWlanFiles();
                wlanVolume.end();
                wlanMode = false;
                mediaOwner.store(MediaOwner::Usb);
                disk.mediaPresent(cardStatus == ESP_OK);
                showScreen(Screen::Usb, "microSD ready");
                console.println("WLAN: switched to USB storage");
                return;
            }
        }
        if (pollMiShareDiscovery(console, false)) {
            pauseWlanFiles();
            receiveMiShare(console, wlanVolume);
            resumeWlanFiles();
        }
        pollWlanFiles();
        delay(2);
        return;
    }

    static uint32_t lastStatus;
    static uint32_t lastUsbSample;
    static uint32_t lastUsbWritten;
    static MediaOwner lastOwner = MediaOwner::Usb;
    const auto owner = mediaOwner.load();
    if (owner != lastOwner) {
        showScreen(owner == MediaOwner::Usb ? Screen::Usb : Screen::Ejected,
                   owner == MediaOwner::Usb ? "microSD ready" : "MultiDrop ready to receive");
        lastOwner = owner;
    }
    const uint32_t now = millis();
    if (owner == MediaOwner::Usb && cardStatus == ESP_OK && now - lastUsbSample >= 250) {
        const uint32_t written = usbWritten.load(std::memory_order_relaxed);
        const uint32_t speed = uint64_t(written - lastUsbWritten) * 1000 / (now - lastUsbSample);
        showUsbActivity(written, speed);
        lastUsbWritten = written;
        lastUsbSample = now;
    }
    while (console.available()) {
        if (console.read() == 'm' && cardStatus == ESP_OK) {
            startMiShareDiscovery(console);
        }
    }
    if (cardStatus == ESP_OK && pollMiShareDiscovery(console, owner == MediaOwner::Usb)) {
        auto expected = MediaOwner::Ejected;
        if (mediaOwner.compare_exchange_strong(expected, MediaOwner::Receiver)) {
            receiveMiShare(console, storage);
            mediaOwner.store(MediaOwner::Ejected);
        }
    }
    if (console && millis() - lastStatus >= 1000) {
        lastStatus = millis();
        console.printf("microSD: %s, sectors: %lu, reset: %s, heap: %u\r\n",
                       esp_err_to_name(cardStatus),
                       static_cast<unsigned long>(card.csd.capacity),
                       resetReasonName(bootReason),
                       unsigned(esp_get_free_heap_size()));
    }
    delay(20);
#endif
}
#endif
