#include "raw_sd.h"
#include <USB.h>
#include <USBMSC.h>
#include <Adafruit_ST7789.h>
#include <atomic>
#include <soc/soc_memory_types.h>

namespace {
USBMSC disk;
Adafruit_ST7789 lcd(&SPI, 10, 8, 9);
GFXcanvas16 frame(240, 135);
std::atomic<uint32_t> reads{0}, writes{0};
std::atomic<bool> ejected{false}, ioError{false};
const char *fault = nullptr;

int32_t io(uint32_t lba, uint32_t offset, uint8_t *data, uint32_t size, bool write) {
    if (ejected.load()) return -1;
    // TinyUSB usually hands us an aligned 4 KiB DMA-capable buffer.
    int32_t n;
    if (offset == 0 && size && size % 512 == 0 && !(uintptr_t(data) & 3) &&
        esp_ptr_dma_capable(data) && uint64_t(lba) + size/512 <= RawSD::card.csd.capacity) {
        auto status = write ? sdmmc_write_sectors(&RawSD::card,data,lba,size/512)
                            : sdmmc_read_sectors(&RawSD::card,data,lba,size/512);
        n = status == ESP_OK ? int32_t(size) : -1;
    } else {
        n = RawSD::transfer(lba, offset, data, size, write);
    }
    if (n < 0) ioError = true;
    else (write ? writes : reads).fetch_add(n, std::memory_order_relaxed);
    return n;
}

constexpr uint16_t night = 0x10e5, cream = 0xff57, pink = 0xfc55, mint = 0x6f38;
void label(int x, int y, const char *s, uint16_t color, int scale = 2) {
    frame.setTextSize(scale);
    frame.setTextColor(color);
    frame.setCursor(x, y);
    frame.print(s);
}

uint64_t fedBytes = 0;

void cat(uint32_t t, bool busy, bool eating, bool asleep, bool sad) {
    int y = 38 + (busy ? (t/125 % 2)*4 : (t/950 % 2)*2);
    for (int x : {18, 70}) {
        frame.fillTriangle(x,y+12,x+4,y-19,x+25,y+6,cream);
        frame.fillTriangle(x+5,y+5,x+7,y-10,x+18,y+5,pink);
    }
    frame.fillRoundRect(14,y,84,61,21,cream);
    for (int x : {35, 77}) {
        frame.fillRoundRect(x-10,y+35,19,7,3,pink);
        if (asleep || t%3550 < 150) frame.fillRect(x-6,y+27,12,3,night);
        else if (sad) label(x-5,y+17,"x",night);
        else {
            frame.fillRoundRect(x-4,y+17,9,15,4,night);
            frame.fillRect(x-2,y+19,3,4,cream);
        }
    }
    if (busy && eating && t/200%2) frame.fillCircle(56,y+40,7,night);
    else label(51,y+30,sad ? "^" : "w",night);
    for (int x : {24,68}) {
        int paw = y+53 + (busy && (t/125+x/40)%2 ? 5 : 0);
        frame.fillRoundRect(x,paw,21,14,6,night);
        frame.fillRoundRect(x+2,paw+2,17,11,5,cream);
    }
    // One new accessory per feeding milestone, reset on power loss.
    if (fedBytes >= 1024*1024) {
        frame.fillTriangle(68,y-6,68,y+10,81,y+2,pink);
        frame.fillTriangle(92,y-6,92,y+10,79,y+2,pink);
        frame.fillCircle(80,y+2,4,night);
    }
    if (fedBytes >= 16*1024*1024) {
        frame.fillRect(54,y-11,4,12,mint);
        frame.fillRoundRect(42,y-16,14,8,4,mint);
        frame.fillRoundRect(57,y-19,14,9,4,mint);
    }
    if (fedBytes >= 128*1024*1024) label(4,6,"*",cream);
    if (asleep) label(98,y-12,"z",mint);
}

void draw(uint32_t now, bool busy, bool eating, uint32_t rate) {
    bool asleep = ejected.load();
    const char *error = fault ? fault : ioError.load() ? "I/O ERROR" : nullptr;
    busy = busy && !asleep && !error;
    uint16_t accent = error || (busy && eating) ? pink : mint;
    frame.fillScreen(night);
    cat(now, busy, eating, asleep, error);
    label(116,19,"M O C H I   /   USB",accent,1);
    label(116,44,error ? error : asleep ? "EJECTED" : !busy ? "READY" :
          eating ? "WRITING" : "READING",cream);
    char detail[32];
    if (error) strcpy(detail, "Check card / USB");
    else if (asleep) strcpy(detail, "Bye, friend!");
    else if (busy) snprintf(detail,sizeof detail,"%lu KiB/s", (unsigned long)(rate/1024));
    else snprintf(detail,sizeof detail,"%.1f GiB total", RawSD::card.csd.capacity/2097152.0);
    label(116,72,detail,accent,1);
    for (int i=0;i<9;i++) {
        int phase = (now/90)%9;
        bool lit = busy && i == (eating ? 8-phase : phase);
        frame.fillRoundRect(116+i*12,96,8,6,2,lit ? accent : 0x31eb);
    }
    lcd.drawRGBBitmap(0,0,frame.getBuffer(),240,135);
}
}

void setup() {
    pinMode(7,OUTPUT);
    digitalWrite(7,LOW);
    SPI.begin(12,-1,11,10);
    lcd.init(135,240);
    lcd.setRotation(1);
    lcd.fillScreen(night);
    digitalWrite(7,HIGH);
    if (!frame.getBuffer()) {
        lcd.setTextColor(pink);
        lcd.print("Display memory error");
        fault = "RAM ERROR";
        return;
    }
    if (RawSD::initCard(SDMMC_FREQ_HIGHSPEED) != ESP_OK && RawSD::initCard() != ESP_OK) {
        fault = "CHECK SD";
        return;
    }
    disk.vendorID("GEEK");
    disk.productID("Mochi microSD");
    disk.productRevision("1.0");
    disk.onRead([](uint32_t l, uint32_t o, void *p, uint32_t n) {
        return io(l,o,static_cast<uint8_t *>(p),n,false);
    });
    disk.onWrite([](uint32_t l, uint32_t o, uint8_t *p, uint32_t n) {
        return io(l,o,p,n,true);
    });
    disk.onStartStop([](uint8_t, bool start, bool loadEject) {
        if (loadEject) {
            ejected = !start;
            disk.mediaPresent(start);
        }
        return true;
    });
    USB.productName("Mochi USB");
    if (!disk.begin(RawSD::card.csd.capacity, RawSD::SectorSize)) {
        fault = "MSC ERROR";
        return;
    }
    disk.mediaPresent(true);
    if (!USB.begin()) fault = "USB ERROR";
}

void loop() {
    static uint32_t sample, rate;
    static bool busy, eating;
    uint32_t now = millis(), elapsed = now - sample;
    if (elapsed >= 400) {
        uint32_t r = reads.exchange(0), w = writes.exchange(0);
        fedBytes += w;
        busy = r || w;
        eating = w > 0;
        rate = uint64_t(eating ? w : r)*1000/elapsed;
        sample = now;
    }
    static uint32_t lastFrame;
    static bool wasBusy;
    if (frame.getBuffer() && (!lastFrame || busy != wasBusy ||
        now-lastFrame >= (busy ? 90u : 140u))) {
        draw(now,busy,eating,rate);
        lastFrame = now;
        wasBusy = busy;
    }
    delay(10);
}
