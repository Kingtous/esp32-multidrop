#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>

// CPIO record boundaries are independent of the Wi-Fi and DvZip packet boundaries.
class AirDropCpio {
public:
    using Open = int (*)(const char *, uint32_t);
    using Write = int (*)(const uint8_t *, size_t);
    using Close = int (*)();

    AirDropCpio(Open open, Write write, Close close) : open(open), write(write), close(close) {}

    bool complete() const { return stage == Stage::End; }

    int push(const uint8_t *data, size_t size) {
        while (size || left == 0) {
            if (stage == Stage::End) {
                while (size--) if (*data++ != 0) return 400;
                return 0;
            }
            const size_t count = std::min<uint64_t>(left, size);
            if (count) {
                if (stage == Stage::Magic || stage == Stage::Header || stage == Stage::Name) {
                    memcpy(field + used, data, count);
                    used += count;
                } else if (stage == Stage::Data) {
                    if (crc) {
                        for (size_t i = 0; i < count; ++i) sum += data[i];
                    }
                    const int status = write(data, count);
                    if (status) return status;
                }
                data += count;
                size -= count;
                left -= count;
                offset += count;
            }
            if (left) return 0;
            const int status = advance();
            if (status) return status;
        }
        return 0;
    }

private:
    enum class Stage { Magic, Header, Name, NamePadding, Data, DataPadding, End };
    Stage stage = Stage::Magic;
    Open open;
    Write write;
    Close close;
    uint8_t field[512]{};
    size_t used = 0;
    uint64_t left = 6, offset = 0, fileSize = 0;
    uint32_t mode = 0, sum = 0, checksum = 0;
    bool aligned = false, crc = false, trailer = false;

    bool number(size_t start, size_t digits, uint8_t base, uint64_t &out) const {
        out = 0;
        for (size_t i = start; i < start + digits; ++i) {
            const uint8_t c = field[i];
            const int value = c >= '0' && c <= '9' ? c - '0' :
                              c >= 'A' && c <= 'F' ? c - 'A' + 10 :
                              c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            if (value < 0 || value >= base) return false;
            out = out * base + value;
        }
        return true;
    }

    uint64_t padding() const { return aligned ? (4 - offset % 4) % 4 : 0; }

    int advance() {
        switch (stage) {
        case Stage::Magic:
            aligned = memcmp(field, "070701", 6) == 0 || memcmp(field, "070702", 6) == 0;
            if (!aligned && memcmp(field, "070707", 6) != 0) return 400;
            crc = aligned && field[5] == '2';
            stage = Stage::Header;
            left = (aligned ? 110 : 76) - used;
            break;
        case Stage::Header: {
            uint64_t nameSize, parsedMode, check = 0;
            const uint8_t base = aligned ? 16 : 8;
            if (!number(aligned ? 14 : 18, aligned ? 8 : 6, base, parsedMode) ||
                !number(aligned ? 54 : 65, aligned ? 8 : 11, base, fileSize) ||
                !number(aligned ? 94 : 59, aligned ? 8 : 6, base, nameSize) ||
                (crc && !number(102, 8, 16, check)) ||
                !nameSize || nameSize > sizeof(field)) return 400;
            mode = parsedMode;
            checksum = check;
            sum = 0;
            stage = Stage::Name;
            used = 0;
            left = nameSize;
            break;
        }
        case Stage::Name:
            if (field[used - 1] || memchr(field, 0, used - 1)) return 400;
            trailer = strcmp(reinterpret_cast<const char *>(field), "TRAILER!!!") == 0;
            if (trailer && fileSize) return 400;
            if (!trailer) {
                const int status = open(reinterpret_cast<const char *>(field), mode);
                if (status) return status;
            }
            stage = Stage::NamePadding;
            left = padding();
            break;
        case Stage::NamePadding:
            stage = trailer ? Stage::End : Stage::Data;
            left = fileSize;
            break;
        case Stage::Data:
            if (crc && sum != checksum) return 400;
            if (const int status = close()) return status;
            stage = Stage::DataPadding;
            left = padding();
            break;
        case Stage::DataPadding:
            stage = Stage::Magic;
            used = 0;
            left = 6;
            break;
        case Stage::End:
            break;
        }
        return 0;
    }
};
