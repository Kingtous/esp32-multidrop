#pragma once
#include <SdFat.h>
#include "raw_sd.h"

namespace {
using namespace RawSD;
class CardBlocks : public FsBlockDevice {
public:
    static int32_t transfer(uint32_t lba, uint32_t offset, uint8_t *buffer,
                            uint32_t length, bool write) {
        return RawSD::transfer(lba, offset, buffer, length, write);
    }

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
}
