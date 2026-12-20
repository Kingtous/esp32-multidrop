#pragma once
#include <Arduino.h>
#include <algorithm>
#include <cstring>
#include <driver/sdmmc_host.h>
#include <esp_attr.h>
#include <sdmmc_cmd.h>

// One card and DMA buffer per firmware. Serialize all access through one owner.
namespace {
namespace RawSD {
constexpr uint16_t SectorSize = 512;
sdmmc_card_t card;
constexpr size_t SectorsPerBatch = 8;
DMA_ATTR uint8_t sector[SectorsPerBatch * SectorSize];

// TinyUSB may split a single sector across callbacks.
int32_t transfer(uint32_t lba, uint32_t offset, uint8_t *buffer,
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

esp_err_t initCard(int maxFreq = SDMMC_FREQ_DEFAULT) {
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.max_freq_khz = maxFreq;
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
} // namespace RawSD
}
