#include "display.h"

#include <Adafruit_ST7789.h>
#include <SPI.h>

namespace {
constexpr int Backlight = 7;
constexpr int DataCommand = 8;
constexpr int Reset = 9;
constexpr int ChipSelect = 10;
constexpr int Mosi = 11;
constexpr int Clock = 12;

constexpr uint16_t Background = 0x0863;
constexpr uint16_t Surface = 0x1166;
constexpr uint16_t Track = 0x1a28;
constexpr uint16_t Ink = 0xefff;
constexpr uint16_t Muted = 0x9d56;
constexpr uint8_t Station[] PROGMEM = {
    0x10, 0x60, 0x38, 0x60, 0x18, 0x60, 0xfe, 0x7e,
    0x7e, 0x7e, 0x06, 0x60, 0x6e, 0x60, 0x6e, 0xfc,
    0x6f, 0xfc, 0x7d, 0xcc, 0x7d, 0x8c, 0x0d, 0x8c,
    0x3f, 0x8c, 0xff, 0xfc, 0xf9, 0xfc, 0x01, 0x8c,
};
constexpr uint8_t Talk[] PROGMEM = {
    0x21, 0x9c, 0x71, 0x9c, 0x39, 0x9c, 0x17, 0xfe,
    0x07, 0xfe, 0xf1, 0x9c, 0xf1, 0x9c, 0x71, 0x9c,
    0x37, 0xff, 0x37, 0xff, 0x3b, 0x9c, 0x3b, 0x9c,
    0x7f, 0x1c, 0x27, 0x1c, 0x02, 0x1c, 0x00, 0x00,
};
constexpr uint8_t Science[] PROGMEM = {
    0x1e, 0x1c, 0xfe, 0xdc, 0x78, 0xfc, 0x18, 0x5c,
    0x18, 0x1c, 0xff, 0x9c, 0xff, 0xdc, 0x38, 0x5c,
    0x3c, 0x1c, 0x7e, 0x1c, 0x78, 0x3f, 0xfb, 0xff,
    0xdb, 0xdc, 0x18, 0x1c, 0x18, 0x1c, 0x18, 0x1c,
};
constexpr uint8_t Tech[] PROGMEM = {
    0x18, 0x60, 0x18, 0x60, 0x1b, 0xfe, 0x7f, 0xfc,
    0x38, 0x60, 0x1b, 0xfc, 0x3f, 0xfc, 0x7d, 0x0c,
    0x79, 0x98, 0x19, 0x98, 0x18, 0xf0, 0x18, 0xf0,
    0x19, 0xf8, 0x3b, 0x9e, 0x32, 0x04, 0x00, 0x00,
};

constexpr uint16_t Pink = 0xfbd1;
constexpr uint16_t Cyan = 0x575f;
constexpr uint16_t Mint = 0x5f95;
constexpr uint16_t Amber = 0xfea9;
constexpr uint16_t Red = 0xfb51;

Adafruit_ST7789 lcd(&SPI, ChipSelect, DataCommand, Reset);
uint16_t accent = Cyan;
uint32_t lastRefresh;
Screen current = Screen::Usb;

const char *title(Screen screen) {
    switch (screen) {
        case Screen::Usb: return "USB storage";
        case Screen::Ejected: return "USB ejected";
        case Screen::Discovery: return "Discoverable";
        case Screen::Offer: return "Incoming offer";
        case Screen::Connecting: return "Joining phone";
        case Screen::Receive: return "Receiving";
        case Screen::Complete: return "Transfer done";
        case Screen::Error: return "Check device";
        case Screen::Wlan: return "WLAN files";
    }
    return "";
}

void drawText(int x, int y, uint8_t size, uint16_t color, const char *text) {
    lcd.setCursor(x, y);
    lcd.setTextSize(size);
    lcd.setTextColor(color);
    lcd.print(text);
}

void drawBrand() {
    constexpr uint16_t mascot[] = {
        0x2004, 0x1008, 0x0810, 0x0420, 0x7ffe, 0xc003, 0x8001,
        0xa245, 0x9c39, 0x8181, 0x8241, 0xc003, 0x7ffe, 0x1008,
    };
    lcd.startWrite();
    for (size_t row = 0; row < 14; ++row) {
        for (int col = 0; col < 16; ++col) {
            if (mascot[row] & (0x8000 >> col)) {
                lcd.writeFillRect(12 + col * 2, 6 + row * 2, 2, 2, Pink);
            }
        }
    }
    lcd.endWrite();
    drawText(55, 12, 2, Pink, "B");
    lcd.drawBitmap(67, 10, Station, 16, 16, Pink);
    lcd.drawFastVLine(92, 10, 18, Track);
    drawText(104, 12, 2, Ink, "TK");
    lcd.drawBitmap(130, 10, Talk, 16, 16, Ink);
    lcd.drawBitmap(147, 10, Science, 16, 16, Ink);
    lcd.drawBitmap(164, 10, Tech, 16, 16, Ink);
    lcd.fillCircle(223, 18, 3, accent);
    lcd.drawFastHLine(11, 39, 218, Track);
}

void drawMeter(const char *text, int pixels) {
    lcd.fillRect(14, 96, 212, 24, Surface);
    drawText(16, 99, 1, Ink, text);
    lcd.fillRoundRect(15, 111, 210, 6, 3, Track);
    if (pixels > 0) {
        lcd.fillRoundRect(15, 111, pixels, 6, min(3, pixels / 2), accent);
    }
}
}

void initDisplay() {
    pinMode(Backlight, OUTPUT);
    digitalWrite(Backlight, LOW);
    SPI.begin(Clock, -1, Mosi, ChipSelect);
    lcd.init(135, 240);
    lcd.setRotation(1);
    lcd.setTextWrap(false);
    digitalWrite(Backlight, HIGH);
}

void showScreen(Screen screen, const char *detail) {
    current = screen;
    lastRefresh = 0;
    accent = screen == Screen::Error ? Red :
             screen == Screen::Offer ? Amber :
             screen == Screen::Complete ? Mint : Cyan;
    lcd.fillScreen(Background);
    drawBrand();
    lcd.fillRoundRect(9, 47, 222, 81, 9, Surface);
    drawText(16, 56, 2, Ink, title(screen));
    drawText(16, 80, 1, Muted, detail);
    if (screen == Screen::Usb) {
        drawMeter("0 KiB written  0 KiB/s", 0);
    }
    if (screen == Screen::Complete) {
        drawMeter("Saved to microSD", 210);
    }
}

void showUsbActivity(uint32_t writtenBytes, uint32_t bytesPerSecond) {
    if (current != Screen::Usb || millis() - lastRefresh < 250) {
        return;
    }
    lastRefresh = millis();
    char text[35];
    snprintf(text, sizeof(text), "%lu KiB written  %lu KiB/s",
             static_cast<unsigned long>(writtenBytes / 1024),
             static_cast<unsigned long>(bytesPerSecond / 1024));
    drawMeter(text, min<uint32_t>(210, bytesPerSecond / 4096));
}

void showReceiveProgress(uint64_t received, uint64_t expected) {
    if (received != expected && millis() - lastRefresh < 150) {
        return;
    }
    lastRefresh = millis();
    const unsigned percent = expected ? received * 100 / expected : 100;
    char text[35];
    snprintf(text, sizeof(text), "%u%%  %llu / %llu KiB", percent,
             static_cast<unsigned long long>(received / 1024),
             static_cast<unsigned long long>(expected / 1024));
    drawMeter(text, percent * 210 / 100);
}

/* The AirDrop transfer screen. Two shapes, because the sender may not declare a size:
   with a total, a real percentage; without one, a sliding block that says "moving"
   without pretending to know how far. Both show the byte count either way, which is the
   number that never lies. */
void showAirDropProgress(uint32_t received, uint32_t total) {
    if (current != Screen::Receive) {
        showScreen(Screen::Receive, "AirDrop");   /* sets current and forces a repaint */
    }
    if (millis() - lastRefresh < 150) {
        return;
    }
    lastRefresh = millis();
    char text[35];
    int pixels;
    if (total > 0) {
        unsigned percent = received >= total ? 100 : unsigned(uint64_t(received) * 100 / total);
        snprintf(text, sizeof(text), "%u%%  %lu / %lu KiB", percent,
                 static_cast<unsigned long>(received / 1024),
                 static_cast<unsigned long>(total / 1024));
        pixels = int(percent) * 210 / 100;
    } else {
        snprintf(text, sizeof(text), "Receiving  %lu KiB",
                 static_cast<unsigned long>(received / 1024));
        /* 30 px block, one step per 3 KiB, wrapping. */
        pixels = 30 + int((received / 3072) % 6) * 30;
    }
    drawMeter(text, pixels);
}

void showWlanAccess(const char *address, uint16_t port, const char *code) {
    char url[36];
    snprintf(url, sizeof(url), "http://%s:%u", address, unsigned(port));
    showScreen(Screen::Wlan, url);
    char login[31];
    snprintf(login, sizeof(login), "User: tk    Code: %s", code);
    drawText(16, 102, 1, Ink, login);
}
