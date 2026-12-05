#ifdef MULTIDROP_USB_NCM

#include "usb_network.h"

#ifdef MULTIDROP_NATIVE_AIRDROP
#define CONFIG_TINYUSB_NCM_ENABLED 1
#else
#define CFG_TUD_NCM 1
#endif
#include <USB.h>
#include <esp32-hal-tinyusb.h>
#include <esp_mac.h>
#include <esp_netif.h>
#include <tusb.h>
#include <device/usbd_pvt.h>
#ifdef MULTIDROP_NATIVE_AIRDROP
#include <class/net/ncm.h>
#endif
#include <atomic>
#include <cstdlib>
#include <cstring>

extern "C" {
uint8_t tud_network_mac_address[6];
}

namespace {
struct Frame {
    uint16_t length;
    uint8_t data[CFG_TUD_NET_MTU];
};

esp_netif_t *network;
QueueHandle_t transmitQueue;
std::atomic<bool> linkUp{false};
std::atomic<bool> drainPending{false};

void drainTransmit() {
    Frame *frame;
    while (linkUp.load() && xQueuePeek(transmitQueue, &frame, 0) == pdTRUE) {
        if (!tud_network_can_xmit(frame->length)) {
            return;
        }
        xQueueReceive(transmitQueue, &frame, 0);
        tud_network_xmit(frame, frame->length);
        free(frame);
    }
}

void drainDeferred(void *) {
    drainPending.store(false);
    drainTransmit();
}

void clearTransmit() {
    Frame *frame;
    while (xQueueReceive(transmitQueue, &frame, 0) == pdTRUE) {
        free(frame);
    }
}

esp_err_t transmit(void *, void *data, size_t length) {
    if (!linkUp.load() || !length || length > CFG_TUD_NET_MTU) {
        return ESP_ERR_INVALID_STATE;
    }
    auto *frame = static_cast<Frame *>(malloc(sizeof(Frame)));
    if (!frame) {
        return ESP_ERR_NO_MEM;
    }
    frame->length = length;
    memcpy(frame->data, data, length);
    if (xQueueSend(transmitQueue, &frame, 0) != pdTRUE) {
        free(frame);
        return ESP_ERR_NO_MEM;
    }
    if (!drainPending.exchange(true)) {
        usbd_defer_func(drainDeferred, nullptr, false);
    }
    return ESP_OK;
}

void freeReceive(void *, void *data) {
    free(data);
}

void resetNetwork(uint8_t port) {
    linkUp.store(false);
    clearTransmit();
    netd_reset(port);
}

uint16_t openNetwork(uint8_t port, const tusb_desc_interface_t *itf, uint16_t length) {
    if (itf->bInterfaceClass != TUSB_CLASS_CDC || itf->bInterfaceSubClass != 0x0d) {
        return 0;
    }
    return netd_open(port, itf, length);
}

bool completeTransfer(uint8_t port, uint8_t endpoint, xfer_result_t result, uint32_t bytes) {
    const bool handled = netd_xfer_cb(port, endpoint, result, bytes);
    drainTransmit();
    return handled;
}

#ifdef MULTIDROP_NATIVE_AIRDROP
uint8_t ncmControlInterface;

// Match the bundled TinyUSB parameters, with both divisors set to 4 as in
// TinyUSB #3914. Current Windows UsbNcm rejects the bundled value of 1.
alignas(4) ntb_parameters_t ntbParameters = {
    .wLength = sizeof(ntb_parameters_t),
    .bmNtbFormatsSupported = 1,
    .dwNtbInMaxSize = CFG_TUD_NCM_IN_NTB_MAX_SIZE,
    .wNdbInDivisor = 4,
    .wNdbInPayloadRemainder = 0,
    .wNdbInAlignment = 4,
    .wReserved = 0,
    .dwNtbOutMaxSize = CFG_TUD_NCM_OUT_NTB_MAX_SIZE,
    .wNdbOutDivisor = 4,
    .wNdbOutPayloadRemainder = 0,
    .wNdbOutAlignment = 4,
    .wNtbOutMaxDatagrams = CFG_TUD_NCM_OUT_MAX_DATAGRAMS_PER_NTB,
};

bool controlNetwork(uint8_t port, uint8_t stage, const tusb_control_request_t *request) {
    if (request->bmRequestType_bit.type == TUSB_REQ_TYPE_CLASS &&
        request->bmRequestType_bit.recipient == TUSB_REQ_RCPT_INTERFACE &&
        request->bmRequestType_bit.direction == TUSB_DIR_IN &&
        request->wIndex == ncmControlInterface && request->bRequest == NCM_GET_NTB_PARAMETERS) {
        return stage != CONTROL_STAGE_SETUP ||
               tud_control_xfer(port, request, &ntbParameters, sizeof(ntbParameters));
    }
    const bool handled = netd_control_xfer_cb(port, stage, request);
    if (handled && stage == CONTROL_STAGE_SETUP &&
        request->bmRequestType_bit.type == TUSB_REQ_TYPE_STANDARD &&
        request->bRequest == TUSB_REQ_SET_INTERFACE) {
        const bool up = request->wValue == 1;
        linkUp.store(up);
        tud_network_link_state(port, up);
        if (!up) {
            clearTransmit();
        }
    }
    return handled;
}
#endif

const usbd_class_driver_t networkDriver = {
#ifdef MULTIDROP_NATIVE_AIRDROP
    "NCM", netd_init, netd_deinit, resetNetwork, openNetwork, controlNetwork,
    completeTransfer, nullptr, nullptr,
#else
#if CFG_TUSB_DEBUG >= CFG_TUD_LOG_LEVEL
    "NCM",
#endif
    netd_init, resetNetwork, openNetwork, netd_control_xfer_cb, completeTransfer, nullptr,
#endif
};

uint16_t networkDescriptor(uint8_t *destination, uint8_t *itf) {
    char mac[13];
    for (unsigned i = 0; i < 6; ++i) {
        snprintf(mac + 2 * i, 3, "%02X", unsigned(tud_network_mac_address[i]));
    }
    // The Arduino descriptor builder retains pointers to string descriptors.
    static char macString[sizeof(mac)];
    memcpy(macString, mac, sizeof(mac));
    const uint8_t label = tinyusb_add_string_descriptor("MultiDrop USB Network");
    const uint8_t macIndex = tinyusb_add_string_descriptor(macString);
    const uint8_t notification = tinyusb_get_free_in_endpoint();
    const uint8_t data = tinyusb_get_free_duplex_endpoint();
    if (!label || !macIndex || !notification || !data) {
        return 0;
    }
    const uint8_t descriptor[] = {
        TUD_CDC_NCM_DESCRIPTOR(*itf, label, macIndex, uint8_t(0x80 | notification),
                               16, data, uint8_t(0x80 | data), 64, CFG_TUD_NET_MTU),
    };
#ifdef MULTIDROP_NATIVE_AIRDROP
    ncmControlInterface = *itf;
#endif
    memcpy(destination, descriptor, sizeof(descriptor));
    *itf += 2;
    return sizeof(descriptor);
}

bool startNetworkInterface() {
    if (esp_netif_init() != ESP_OK) {
        return false;
    }
    static esp_netif_ip_info_t addressing{};
    IP4_ADDR(&addressing.ip, 192, 168, 77, 1);
    IP4_ADDR(&addressing.netmask, 255, 255, 255, 0);

    esp_netif_inherent_config_t base{};
    base.flags = esp_netif_flags_t(ESP_NETIF_DHCP_SERVER | ESP_NETIF_FLAG_AUTOUP);
    base.ip_info = &addressing;
    base.if_key = "MULTIDROP_USB";
    base.if_desc = "usb";
    base.route_prio = 0;
    memcpy(base.mac, tud_network_mac_address, sizeof(base.mac));
    base.mac[5] ^= 1;

    esp_netif_driver_ifconfig_t driver{};
    driver.handle = &network;
    driver.transmit = transmit;
    driver.driver_free_rx_buffer = freeReceive;
    const esp_netif_config_t config = {&base, &driver, ESP_NETIF_NETSTACK_DEFAULT_ETH};
    network = esp_netif_new(&config);
    if (!network) {
        return false;
    }

    uint8_t offerRouter = 0;
    if (esp_netif_dhcps_option(network, ESP_NETIF_OP_SET, ESP_NETIF_ROUTER_SOLICITATION_ADDRESS,
                             &offerRouter, sizeof(offerRouter)) != ESP_OK) {
        return false;
    }
    esp_netif_action_start(network, nullptr, 0, nullptr);
    esp_netif_action_connected(network, nullptr, 0, nullptr);
    esp_netif_dhcp_status_t status;
    return esp_netif_dhcps_get_status(network, &status) == ESP_OK &&
           status == ESP_NETIF_DHCP_STARTED;
}
}

extern "C" usbd_class_driver_t const *usbd_app_driver_get_cb(uint8_t *count) {
    *count = 1;
    return &networkDriver;
}

extern "C" void tud_network_link_state_cb(bool up) {
    linkUp.store(up);
    if (!up) {
        clearTransmit();
    }
}

extern "C" uint16_t tud_network_xmit_cb(uint8_t *out, void *context, uint16_t length) {
    const auto *frame = static_cast<const Frame *>(context);
    memcpy(out, frame->data, length);
    return length;
}

extern "C" bool tud_network_recv_cb(const uint8_t *data, uint16_t length) {
    if (network && length >= 14 && length <= CFG_TUD_NET_MTU) {
        void *packet = malloc(length);
        if (packet) {
            memcpy(packet, data, length);
            esp_netif_receive(network, packet, length, packet);
        }
    }
    tud_network_recv_renew();
    return true;
}

bool startUsbNetwork(Print &log) {
#ifdef MULTIDROP_NATIVE_AIRDROP
    // Both CDC serial and CDC-NCM describe their interface groups with IADs.
    USB.usbClass(TUSB_CLASS_MISC);
    USB.usbSubClass(MISC_SUBCLASS_COMMON);
    USB.usbProtocol(MISC_PROTOCOL_IAD);
#endif
    transmitQueue = xQueueCreate(8, sizeof(Frame *));
    if (!transmitQueue || esp_read_mac(tud_network_mac_address, ESP_MAC_WIFI_STA) != ESP_OK) {
        return false;
    }
    tud_network_mac_address[0] = (tud_network_mac_address[0] | 0x02) & 0xfe;
    tud_network_mac_address[5] ^= 0x80;
    if (!startNetworkInterface() ||
        tinyusb_enable_interface(USB_INTERFACE_CUSTOM, TUD_CDC_NCM_DESC_LEN, networkDescriptor) != ESP_OK) {
        log.println("USB NCM: could not initialize network or DHCP");
        return false;
    }
    return true;
}
#endif
