#include "display.h"
#include "mi_share.h"
#include <BLEDevice.h>
#include <WiFi.h>
#if MISHARE_WIFI_ONLY_TRANSFER
#include <esp_bt.h>
#include <esp_wifi.h>
#endif
#include <atomic>
#include <mbedtls/aes.h>
#include <mbedtls/base64.h>
#include "mi_share_files.h"
#include <BLEScan.h>
#include <esp_system.h>

namespace {
/* THE BLE API CHANGED MEANING BETWEEN THE TWO CORES THIS FIRMWARE IS BUILT AGAINST.
 *
 * arduino-esp32 2.x made BLE's advertisement payload an std::string; 3.x went back to
 * Arduino's String. The USB-NCM environment builds against 2.x and the combined
 * AirDrop+MiShare environment against 3.x, so the three places that touch manufacturer
 * data are written in terms of whichever one the core provides.
 *
 * ADV_TYPE_NONCONN_IND is the esp_ble_adv_type_t enumerator 0x03. 2.x takes the enum and
 * has it in scope; 3.x takes a uint8_t and no longer pulls esp_gap_ble_api.h in through
 * BLEAdvertising.h, so both the name and the type are gone there. The value is fixed by
 * the Bluetooth spec and by every IDF that has this API. */
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
using BleAdvString = String;
#define MISHARE_ADV_TYPE 0x03
#else
using BleAdvString = std::string;
#define MISHARE_ADV_TYPE ADV_TYPE_NONCONN_IND
#endif

constexpr char DeviceName[] = "MultiDrop";
constexpr uint16_t CompanyId = 0x038f;
constexpr uint32_t OfferLifetimeMs = 20000;
uint16_t deviceId;
bool discovering;
uint32_t offerReceivedAt;

BLEAdvertisementData discoveryAdvertisement;

struct Offer {
    uint16_t sender;
    uint16_t task;
    uint8_t files;
    uint8_t channel;
    uint16_t nonce;
    bool direct;
    uint8_t name[4];
    uint8_t hostTail[2];
    bool hasHost;
};

QueueHandle_t offers;
Offer lastOffer{};
bool pendingOffer;
Offer triedOffer{};
uint32_t attemptedAt;
std::atomic<uint8_t> disconnectReason{0};

uint16_t readLe(const uint8_t *data) {
    return data[0] | (uint16_t(data[1]) << 8);
}

void logHex(Print &log, const char *label, const uint8_t *data, size_t length) {
    log.print(label);
    for (size_t i = 0; i < length; ++i) {
        log.printf("%02x", unsigned(data[i]));
    }
    log.println();
}

// Format from Tandem's HyperOS PC-mode receiver (tandem/mtapc.py).
bool parseOffer(const uint8_t *data, size_t length, Offer &offer) {
    if (length < 8 || readLe(data) != CompanyId ||
        data[3] != 0x11 || data[4] != 0 || data[5] != 0x11 ||
        (data[6] != 0x12 && data[6] != 0x02)) {
        return false;
    }
    bool hasSender = false;
    bool addressedToUs = false;
    for (size_t pos = 7; pos < length;) {
        const uint8_t tag = data[pos++];
        const uint8_t type = tag & 0x0f;
        const size_t size = type <= 2 ? 0 : tag >> 4;
        if (size > length - pos) {
            return false;
        }
        const uint8_t *value = data + pos;
        if (type == 4 && size == 2) {
            offer.sender = readLe(value);
            hasSender = true;
        } else if (type == 8 && size >= 9 && (value[0] & 7) == 1) {
            addressedToUs = readLe(value + 3) == deviceId;
            offer.task = readLe(value + 5);
            offer.files = value[1];
            offer.channel = value[2];
            offer.nonce = readLe(value + 7);
            offer.direct = (value[0] & 0x10) != 0;
            memcpy(offer.name, value + 9, min(size - 9, sizeof(offer.name)));
        } else if (type == 15 && size == 2) {
            memcpy(offer.hostTail, value, sizeof(offer.hostTail));
            offer.hasHost = true;
        }
        pos += size;
    }
    return hasSender && addressedToUs && offer.files > 0;
}

class OfferListener : public BLEAdvertisedDeviceCallbacks {
    void onResult(BLEAdvertisedDevice device) override {
        if (!device.haveManufacturerData()) {
            return;
        }
        const BleAdvString data = device.getManufacturerData();
        Offer offer{};
        if (parseOffer(reinterpret_cast<const uint8_t *>(data.c_str()), data.length(), offer)) {
            xQueueSend(offers, &offer, 0);
        }
    }
};

OfferListener listener;

bool sameOffer(const Offer &a, const Offer &b) {
    return a.sender == b.sender && a.task == b.task && a.nonce == b.nonce;
}

void scanFinished(BLEScanResults) {}

bool initDiscovery() {
    offers = xQueueCreate(8, sizeof(Offer));
    if (!offers) {
        return false;
    }
    deviceId = 1 + esp_random() % 65535;
    BLEDevice::init(DeviceName);
    auto *scanner = BLEDevice::getScan();
    scanner->setAdvertisedDeviceCallbacks(&listener, true);
    scanner->setActiveScan(false);

    constexpr uint8_t nameLength = sizeof(DeviceName) - 1;
    const uint8_t header[] = {
        uint8_t(CompanyId), uint8_t(CompanyId >> 8),
        uint8_t(12 + nameLength), 0x11, 0, 0x11, 0x12,
        uint8_t((nameLength << 4) | 3),
    };
    const uint8_t capabilities[] = {
        0x24, uint8_t(deviceId), uint8_t(deviceId >> 8),
        // Capability bit 3 advertises 5 GHz support. The ESP32-S3 is 2.4 GHz only.
        0x38, 0x40, 0x04, 0x30,
    };
    /* Assembled as bytes, not as a string. Both candidate string types lost the buffer
       operations this used to call -- Arduino's String has append() only for String in
       3.x, and std::string's append(const char*, n) is a different overload set -- so the
       payload is built in one array and handed over once. Byte-for-byte identical to the
       order the protocol specifies: header, device name, capability bytes. */
    uint8_t payload[sizeof(header) + nameLength + sizeof(capabilities)];
    memcpy(payload, header, sizeof(header));
    memcpy(payload + sizeof(header), DeviceName, nameLength);
    memcpy(payload + sizeof(header) + nameLength, capabilities, sizeof(capabilities));
    BLEAdvertisementData advertisement;
    advertisement.setFlags(0x06);
    advertisement.setManufacturerData(
        BleAdvString(reinterpret_cast<const char *>(payload), sizeof(payload)));
    auto *advertiser = BLEDevice::getAdvertising();
    advertiser->setAdvertisementType(MISHARE_ADV_TYPE);
    advertiser->setScanResponse(false);
    discoveryAdvertisement = advertisement;
    advertiser->setAdvertisementData(discoveryAdvertisement);
    return true;
}
}

void startMiShareDiscovery(Print &log) {
    if (discovering) {
        log.println("MiShare: MultiDrop is already discoverable");
        return;
    }
    if (!offers && !initDiscovery()) {
        log.println("MiShare: cannot allocate offer queue");
        return;
    }
    xQueueReset(offers);
    if (!BLEDevice::getScan()->start(0, scanFinished)) {
        log.println("MiShare: BLE scan failed to start");
        return;
    }
    BLEDevice::getAdvertising()->setAdvertisementData(discoveryAdvertisement);
    BLEDevice::startAdvertising();
    discovering = true;
    log.println("MiShare: MultiDrop automatic discovery active");
}

bool pollMiShareDiscovery(Print &log, bool usbOwnsCard) {
    if (!discovering) {
        return false;
    }
    const uint32_t now = millis();
    if (pendingOffer && now - offerReceivedAt >= OfferLifetimeMs) {
        pendingOffer = false;
        log.println("MiShare: offer expired; send it again");
        if (usbOwnsCard) {
            showScreen(Screen::Usb, "microSD ready");
        }
    }
    Offer offer;
    while (xQueueReceive(offers, &offer, 0) == pdTRUE) {
        if ((pendingOffer && sameOffer(offer, lastOffer)) ||
            (attemptedAt && now - attemptedAt < 60000 && sameOffer(offer, triedOffer))) {
            continue;
        }
        log.printf("MiShare offer: sender=%04x task=%04x files=%u\r\n",
                   unsigned(offer.sender), unsigned(offer.task), unsigned(offer.files));
        log.printf("MiShare offer: nonce=%04x channel=%u direct=%u host=%d name=",
                   unsigned(offer.nonce), unsigned(offer.channel), unsigned(offer.direct),
                   int(offer.hasHost));
        for (uint8_t byte : offer.name) {
            log.printf("%02x", unsigned(byte));
        }
        log.println();
        showScreen(Screen::Offer, usbOwnsCard ? "Eject USB to receive" : "Accepting automatically");
        lastOffer = offer;
        offerReceivedAt = now;
        pendingOffer = true;
        break;
    }
    return pendingOffer;
}

void receiveMiShare(Print &log, FsBlockDevice &storage) {
    FsVolume volume;
    if (!volume.begin(&storage, false, 1) && !volume.begin(&storage, false, 0)) {
        triedOffer = lastOffer;
        attemptedAt = millis();
        pendingOffer = false;
        showScreen(Screen::Error, "Cannot mount microSD");
        log.println("MiShare: cannot mount microSD");
        return;
    }
    receiveMiShare(log, volume);
    volume.end();
}

void receiveMiShare(Print &log, FsVolume &volume) {
    const Offer offer = lastOffer;
    pendingOffer = false;
    triedOffer = offer;
    attemptedAt = millis();

    auto *advertiser = BLEDevice::getAdvertising();
    advertiser->stop();
    BLEDevice::getScan()->stop();
    discovering = false;

    const uint8_t response[] = {
        uint8_t(CompanyId), uint8_t(CompanyId >> 8),
        0x0d, 0x11, 0, 0x11, 0x12, 0x24, uint8_t(deviceId), uint8_t(deviceId >> 8),
        0x78, 0x13, uint8_t(offer.sender), uint8_t(offer.sender >> 8),
        uint8_t(offer.task), uint8_t(offer.task >> 8),
    };
    BLEAdvertisementData advertisement;
    advertisement.setFlags(0x06);
    advertisement.setManufacturerData(BleAdvString(reinterpret_cast<const char *>(response), sizeof(response)));
    advertiser->setAdvertisementData(advertisement);
    advertiser->start();
    logHex(log, "MiShare: accept advert ", response, sizeof(response));
    log.printf("MiShare: accepted task %04x; waiting for hotspot\r\n", unsigned(offer.task));

    // Fixed interoperability parameters from the MiShare PC-mode protocol.
    const uint8_t key[] = {0x15,0xc8,0x76,0x1d,0x9e,0x36,0x45,0x6b,0x9a,0xf3,0x5e,0x1d,0x08,0x46,0x65,0xa5};
    uint8_t iv[] = {0x02,0x05,0x0b,0x11,0x17,0x1f,0x29,0x2f,0x3b,0x43,0x49,0x53,0x61,0x67,0x6d,0x7f};
    uint8_t block[16] = {uint8_t(offer.sender), uint8_t(offer.sender >> 8),
                         uint8_t(offer.nonce), uint8_t(offer.nonce >> 8)};
    if (!offer.direct) {
        memcpy(block + 4, offer.name, sizeof(offer.name));
    }
    memset(block + 8, 8, 8);
    uint8_t encrypted[16];
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    mbedtls_aes_setkey_enc(&aes, key, 128);
    mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_ENCRYPT, sizeof(block), iv, block, encrypted);
    mbedtls_aes_free(&aes);
    uint8_t password[25]{};
    size_t outputSize;
    mbedtls_base64_encode(password, sizeof(password), &outputSize, encrypted, sizeof(encrypted));
    password[8] = 0;

    char ssid[24];
    snprintf(ssid, sizeof(ssid), offer.direct ? "DIRECT-%04x" : "ap_mishare_%04x", unsigned(offer.sender));
    log.printf("MiShare: target SSID \"%s\", channel hint %u\r\n",
               ssid, unsigned(offer.channel));

    // Flush after every step: on a panic the USB CDC TX buffer is lost, so an
    // unflushed line may not be the last one executed.
    const auto step = [&log](const char *text) {
        log.println(text);
        log.flush();
        delay(20);
    };

    step("MiShare: wifi step 1 persistent");
    WiFi.persistent(false);
    step("MiShare: wifi step 2 mode STA");
    WiFi.mode(WIFI_STA);
    step("MiShare: wifi step 3 autoReconnect false");
    WiFi.setAutoReconnect(false);
    // NOTE: do not call WiFi.setSleep(false) here. On this core (ESP32-S3 +
    // BLE advertising) esp_wifi_set_ps(WIFI_PS_NONE) panics.
    disconnectReason.store(0);
    step("MiShare: wifi step 4 event register");
    const auto event = WiFi.onEvent([](arduino_event_id_t, arduino_event_info_t info) {
        disconnectReason.store(info.wifi_sta_disconnected.reason);
    }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
    step("MiShare: wifi step 5 event registered");

    // List what the 2.4 GHz radio can actually see. A hidden phone AP shows up
    // with an empty SSID, so also match on the channel hinted by the offer.
    showScreen(Screen::Connecting, "Scanning for phone AP");
    // Give the phone a moment to bring its temporary AP up after the accept.
    delay(1500);
    step("MiShare: wifi step 6 scan start");
    const int networkCount = WiFi.scanNetworks(false, true);
    log.printf("MiShare: wifi step 7 scan done %d, heap %u\r\n",
               networkCount, unsigned(esp_get_free_heap_size()));
    log.flush();
    bool apSeen = false;
    int apChannel = offer.channel;
    log.printf("MiShare: scan found %d networks\r\n", networkCount);
    log.flush();
    for (int i = 0; i < networkCount; ++i) {
        const String seenSsid = WiFi.SSID(i);
        const int seenChannel = WiFi.channel(i);
        log.printf("MiShare:   \"%s\" ch %d rssi %d auth %d bssid %s\r\n",
                   seenSsid.c_str(), seenChannel, int(WiFi.RSSI(i)),
                   int(WiFi.encryptionType(i)), WiFi.BSSIDstr(i).c_str());
        if (seenSsid == ssid) {
            apSeen = true;
            apChannel = seenChannel;
        } else if (!seenSsid.length() && offer.channel > 0 && seenChannel == offer.channel) {
            apSeen = true;
        }
    }
    WiFi.scanDelete();
    if (offer.channel > 14) {
        log.println("MiShare: WARNING offer reports a 5 GHz channel; ESP32-S3 is 2.4 GHz only");
    }

    showScreen(Screen::Connecting, ssid);
    log.printf("MiShare: joining %s (apSeen=%d, channel %d)\r\n",
               ssid, int(apSeen), apChannel > 14 ? 0 : apChannel);
    const uint32_t started = millis();
    uint32_t lastAttempt = started;
    uint8_t attempt = 0;
    uint8_t lastReason = 0;
    bool retry = false;
    wl_status_t lastStatus = WiFi.status();
    char detail[32];
    while (WiFi.status() != WL_CONNECTED && millis() - started < 30000) {
        const uint32_t now = millis();
        const auto failure = disconnectReason.exchange(0);
        if (failure) {
            lastReason = failure;
            retry = true;
            log.printf("MiShare: Wi-Fi disconnect reason %u\r\n", unsigned(failure));
        }
        const auto current = WiFi.status();
        if (current != lastStatus) {
            log.printf("MiShare: Wi-Fi status %d -> %d\r\n", int(lastStatus), int(current));
            lastStatus = current;
        }
        const uint32_t sinceAttempt = now - lastAttempt;
        if (attempt == 0 || (retry && sinceAttempt >= 1500) || sinceAttempt >= 10000) {
            const int channel = attempt == 0 && apChannel > 0 && apChannel <= 14 ? apChannel : 0;
            log.printf("MiShare: calling WiFi.begin attempt %u, channel %d\r\n",
                       unsigned(attempt + 1), channel);
            log.flush();
            const auto status = WiFi.begin(ssid, reinterpret_cast<const char *>(password), channel);
            ++attempt;
            log.printf("MiShare: Wi-Fi attempt %u, channel %d, status %d\r\n",
                       unsigned(attempt), channel, int(status));
            snprintf(detail, sizeof(detail), "attempt %u ch %d%s", unsigned(attempt),
                     channel, apSeen ? "" : " ap not seen");
            showScreen(Screen::Connecting, detail);
            lastAttempt = now;
            retry = false;
        }
        delay(100);
    }
    WiFi.removeEvent(event);
    advertiser->stop();

    if (WiFi.status() == WL_CONNECTED) {
        log.printf("MiShare: joined %s, ip=%s gw=%s mask=%s ch=%d rssi=%d\r\n",
                   ssid, WiFi.localIP().toString().c_str(),
                   WiFi.gatewayIP().toString().c_str(),
                   WiFi.subnetMask().toString().c_str(), int(WiFi.channel()), int(WiFi.RSSI()));
        const IPAddress local = WiFi.localIP();
        const IPAddress gateway = WiFi.gatewayIP();
        IPAddress server = gateway;
        IPAddress alternate;
        if (offer.hasHost && (offer.hostTail[0] || offer.hostTail[1])) {
            // The APK advertises only the last two octets, including on 10.x hotspots.
            const IPAddress advertised(local[0], local[1], offer.hostTail[0], offer.hostTail[1]);
            const uint32_t mask = WiFi.subnetMask();
            if (advertised != local &&
                (uint32_t(advertised) & mask) == (uint32_t(local) & mask)) {
                server = advertised;
                alternate = gateway;
            } else {
                // The sender may bind HTTPS to its 192.168.x.x Wi-Fi address
                // even when Android assigns the tethering link a 10.x subnet.
                alternate = IPAddress(192, 168, offer.hostTail[0], offer.hostTail[1]);
            }
            log.printf("MiShare: BLE host suffix %u.%u\r\n",
                       unsigned(offer.hostTail[0]), unsigned(offer.hostTail[1]));
        }
        log.printf("MiShare: HTTPS server %s:9999 (gateway %s)\r\n",
                   server.toString().c_str(), gateway.toString().c_str());
#if MISHARE_WIFI_ONLY_TRANSFER
        // IDF 4.4 cannot disable Wi-Fi modem sleep with the BT controller active.
        BLEDevice::deinit(false);
        const auto btState = esp_bt_controller_get_status();
        const esp_err_t noSleep = btState == ESP_BT_CONTROLLER_STATUS_IDLE
            ? esp_wifi_set_ps(WIFI_PS_NONE) : ESP_ERR_INVALID_STATE;
        log.printf("MiShare: Wi-Fi-only test, BT state %d, disable modem sleep %s\r\n",
                   int(btState), esp_err_to_name(noSleep));
#endif
        const bool success = pullMiShareFiles(log, volume, server, alternate, deviceId, offer.task);
#if MISHARE_WIFI_ONLY_TRANSFER
        if (noSleep == ESP_OK) {
            esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
        }
#endif
        showScreen(success ? Screen::Complete : Screen::Error,
                   success ? "Reconnect USB to view files" : "See serial log");
        log.println(success ? "MiShare: transfer complete" : "MiShare: transfer failed");
    } else {
        const char *reason = offer.channel > 14 ? "Phone reports a 5 GHz channel" :
                             lastReason == WIFI_REASON_NO_AP_FOUND ? "Phone hotspot not found" :
                             lastReason == WIFI_REASON_AUTH_FAIL || lastReason == WIFI_REASON_HANDSHAKE_TIMEOUT ?
                             "Hotspot authentication failed" : "Phone hotspot timed out";
        showScreen(Screen::Error, reason);
        log.printf("MiShare: hotspot connection timed out (%s) apSeen=%d lastReason=%u\r\n",
                   ssid, int(apSeen), unsigned(lastReason));
    }
    WiFi.setAutoReconnect(false);
    WiFi.disconnect(true);
#if MISHARE_WIFI_ONLY_TRANSFER
    BLEDevice::init(DeviceName);
#endif
    startMiShareDiscovery(log);
}
