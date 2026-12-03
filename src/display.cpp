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
    }
    return "";
}

void drawText(int x, int y, uint8_t size, uint16_t color, const char *text) {
    lcd.setCursor(x, y);
    lcd.setTextSize(size);
    lcd.setTextColor(color);
    lcd.print(text);
}

void drawMeter(const char *text, int pixels) {
    lcd.fillRect(14, 89, 212, 23, Surface);
    drawText(15, 92, 1, Ink, text);
    lcd.fillRoundRect(15, 104, 210, 5, 2, Track);
    if (pixels > 0) {
        lcd.fillRoundRect(15, 104, pixels, 5, 2, accent);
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
    lcd.fillCircle(15, 14, 4, accent);
    drawText(26, 10, 1, Ink, "MULTIDROP");
    drawText(178, 10, 1, Muted, "S3 GEEK");
    lcd.drawFastHLine(11, 26, 218, Track);
    lcd.fillRoundRect(9, 34, 222, 89, 9, Surface);
    drawText(15, 44, 2, Ink, title(screen));
    drawText(15, 71, 1, Muted, detail);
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
