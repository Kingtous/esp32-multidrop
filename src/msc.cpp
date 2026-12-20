#include "raw_sd.h"
#include "boot_play.h"
#include <USB.h>
#include <USBMSC.h>
#include <Adafruit_ST7789.h>
#include <atomic>
#include <mutex>
#include <soc/soc_memory_types.h>

#include "card_blocks.h"
#include "wlan_files.h"
#include <Preferences.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <esp_jpg_decode.h>
#include <qrcode.h>

namespace {
USBCDC console;
Preferences pet;
CardBlocks blocks;
FsVolume album;
bool savedOK, localMode, hotspot;
uint64_t savedBytes;
uint32_t lastSave, lastMeal, slides, bootTime;
char ssid[18], wifiKey[13], pinCode[9];

std::atomic<bool> seenHost{false};
std::mutex owner;

USBMSC disk;
Adafruit_ST7789 lcd(&SPI, 10, 8, 9);
GFXcanvas16 frame(240, 135);
std::atomic<uint32_t> reads{0}, writes{0}, lastIO{0};
std::atomic<bool> ejected{false}, ioError{false};
const char *fault = nullptr;

// Only the MSC callback schedules reads. Drain the single outstanding DMA
// before every other card operation, especially writes and ownership changes.
constexpr uint32_t chunk = 4096;
DMA_ATTR uint8_t ahead[chunk];
TaskHandle_t reader;
SemaphoreHandle_t done;
uint32_t target, previousEnd, hits, calls, slowest, readTime, writeTime, writeCalls;
bool pending, ready;
Playground play;
uint16_t rx[56], tx[56];
portMUX_TYPE statsLock = portMUX_INITIALIZER_UNLOCKED;
uint32_t windowReads, windowHits, windowReadTime, windowWrites, windowWriteTime;
unsigned readUs, writeUs, hitPercent;

void prefetch(void *) {
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        ready = sdmmc_read_sectors(&RawSD::card, ahead, target, chunk/512) == ESP_OK;
        xSemaphoreGive(done);
    }
}

bool drain() {
    if (!pending) return false;
    xSemaphoreTake(done, portMAX_DELAY);
    pending = false;
    return ready;
}

int32_t io(uint32_t lba, uint32_t offset, uint8_t *data, uint32_t size, bool write) {
    std::lock_guard<std::mutex> lock(owner);
    seenHost = true;
    if (ejected.load()) return -1;
    lastIO.store(millis(),std::memory_order_relaxed);
    uint32_t begin = micros();
    bool hit = drain() && !write && !offset && size == chunk && lba == target;
    // TinyUSB usually hands us an aligned 4 KiB DMA-capable buffer.
    int32_t n;
    if (hit) {
        memcpy(data, ahead, chunk);
        hits++;
        n = chunk;
    } else if (offset == 0 && size && size % 512 == 0 && !(uintptr_t(data) & 3) &&
        esp_ptr_dma_capable(data) && uint64_t(lba) + size/512 <= RawSD::card.csd.capacity) {
        auto status = write ? sdmmc_write_sectors(&RawSD::card,data,lba,size/512)
                            : sdmmc_read_sectors(&RawSD::card,data,lba,size/512);
        n = status == ESP_OK ? int32_t(size) : -1;
    } else {
        n = RawSD::transfer(lba, offset, data, size, write);
    }
    uint32_t taken = micros() - begin;
    portENTER_CRITICAL(&statsLock);
    if (write) {
        windowWrites++;
        windowWriteTime+=taken;
    } else {
        windowReads++;
        windowHits+=hit;
        windowReadTime+=taken;
    }
    portEXIT_CRITICAL(&statsLock);
    slowest = std::max(slowest,taken);
    if (write) { writeTime += taken; ++writeCalls; }
    else { readTime += taken; ++calls; }
    if (reader && !write && !offset && n == chunk) {
        if (previousEnd && lba == previousEnd && uint64_t(lba)+2*chunk/512 <= RawSD::card.csd.capacity) {
            target = lba + chunk/512;
            pending = true;
            xTaskNotifyGive(reader);
        }
        previousEnd = lba + chunk/512;
    } else previousEnd = 0;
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

void heart(int x, int y, uint16_t color) {
    frame.fillCircle(x-3,y,3,color);
    frame.fillCircle(x+3,y,3,color);
    frame.fillTriangle(x-6,y+1,x+6,y+1,x,y+8,color);
}

void dashboard() {
    char s[48];
    frame.fillScreen(night);
    snprintf(s,sizeof s,"R %4u",unsigned(rx[55]));
    label(7,6,s,mint);
    snprintf(s,sizeof s,"W %4u",unsigned(tx[55]));
    label(90,6,s,pink);
    label(188,10,"KiB/s",cream,1);
    frame.fillRoundRect(5,26,230,48,6,0x2128);
    for (int y : {31,50,69}) frame.drawFastHLine(10,y,220,0x31eb);
    for (int i=1;i<56;i++) {
        int x=10+i*4;
        for (auto data : {rx,tx}) {
            int a=std::min(37,int(data[i-1])*37/1188);
            int b=std::min(37,int(data[i])*37/1188);
            if (a || b) frame.drawLine(x-4,69-a,x,69-b,data==rx?mint:pink);
        }
    }
    unsigned load=std::min(100u,(rx[55]+tx[55])*100u/1188);
    snprintf(s,sizeof s,"USB %3u%%   PREFETCH %3u%%",load,hitPercent);
    label(9,81,s,cream,1);
    snprintf(s,sizeof s,"I/O AVG   R %u   W %u us",readUs,writeUs);
    label(9,97,s,cream,1);
    snprintf(s,sizeof s,"FED %llu MiB",fedBytes>>20);
    label(9,116,s,pink,1);
    label(152,116,"TAP > MOCHI",mint,1);
}

void fishing(uint32_t now) {
    frame.fillScreen(night);
    char line[40];
    snprintf(line,sizeof line,"COMBO %02u     BEST %02u",play.streak,play.best);
    label(49,8,line,cream,1);
    frame.fillRoundRect(7,51,226,54,9,0x11ab);
    frame.fillRoundRect(96,51,49,54,6,0x23d1);
    frame.drawRoundRect(96,51,49,54,6,mint);
    for (int x=10;x<232;x+=3)
        frame.fillCircle(x,57+int(2*sinf(x*.15f+now*.004f)),1,0x65db);
    for (int i=0;i<9;i++)
        frame.drawCircle(16+i*26,97-((now/48+i*13)%33),1+i%3,0x5536);
    frame.fillTriangle(113,45,127,45,120,52,mint);
    int x=play.fishX(now), y=79+int(3*sinf(now*.009f));
    int d=play.fishX(now+10)>=x?1:-1;
    frame.fillTriangle(x-5*d,y,x-13*d,y-6,x-13*d,y+6,0xfca8);
    frame.fillRoundRect(x-8,y-6,17,13,6,0xff28);
    frame.fillCircle(x+4*d,y-1,2,night);
    frame.drawFastVLine(x-2*d,y-4,8,cream);
    if (play.feedback) {
        label(78,24,play.caught?"YUMMY!":"MISS...",play.caught?pink:cream);
        if (play.caught) heart(169,29,pink);
    } else label(58,29,"RELEASE IN THE GREEN",mint,1);
    label(10,116,"TAP: CATCH",cream,1);
    label(155,116,"HOLD: EXIT",pink,1);
}

void sampleGraph(uint32_t r,uint32_t w,uint32_t elapsed) {
    if (!elapsed) return;
    memmove(rx,rx+1,sizeof(rx)-sizeof(rx[0]));
    memmove(tx,tx+1,sizeof(tx)-sizeof(tx[0]));
    rx[55]=uint64_t(r)*1000/elapsed/1024;
    tx[55]=uint64_t(w)*1000/elapsed/1024;
    portENTER_CRITICAL(&statsLock);
    if (windowReads) {
        hitPercent=windowHits*100/windowReads;
        readUs=windowReadTime/windowReads;
    }
    if (windowWrites) writeUs=windowWriteTime/windowWrites;
    windowReads=windowHits=windowReadTime=windowWrites=windowWriteTime=0;
    portEXIT_CRITICAL(&statsLock);
}

void cat(uint32_t t, bool busy, bool eating, bool asleep, bool sad) {
    bool joy=play.happy && !sad && !asleep;
    int y = 37 + int((busy?3:2)*sinf(t/(busy?85.f:470.f)));
    if (joy) y-=int(9*fabsf(sinf(t/130.f)));
    frame.fillRoundRect(12,100,90,15,7,0x2929);
    for (int k=0;k<6;k++) {
        int sx=6+(k*37)%102, sy=8+(k*47)%113;
        int r=(t/370+k)%3;
        frame.drawFastHLine(sx-r,sy,2*r+1,0x8496);
        frame.drawFastVLine(sx,sy-r,2*r+1,0x8496);
    }
    for (int i=0;i<25;i++)
        frame.fillCircle(89+i/2,92-i+int(sinf(t/350.f)*i/4),5,i<18?cream:0xf52e);
    for (int x : {18, 70}) {
        frame.fillTriangle(x,y+12,x+4,y-19,x+25,y+6,cream);
        frame.fillTriangle(x+5,y+5,x+7,y-10,x+18,y+5,pink);
    }
    frame.fillRoundRect(14,y,84,61,21,cream);
    for (int x : {35, 77}) {
        frame.fillRoundRect(x-10,y+35,19,7,3,pink);
        if (joy) heart(x,y+22,0xe26e);
        else if (asleep || t%3550 < 150) frame.fillRect(x-6,y+27,12,3,night);
        else if (sad) label(x-5,y+17,"x",night);
        else {
            x+=busy?3:int(2*sinf(t/920.f));
            frame.fillRoundRect(x-5,y+16,11,16,5,night);
            frame.fillCircle(x+2,y+28,1,0x8cbe);
            frame.fillRect(x-2,y+19,3,4,cream);
        }
    }
    frame.fillTriangle(53,y+32,59,y+32,56,y+35,0xf36e);
    if (busy && eating) {
        frame.fillCircle(56,y+41,6,night);
        frame.fillCircle(56,y+44,3,pink);
        int dx=54-int(t%600)*54/600;
        frame.fillCircle(56+dx,y+41-int(6*sinf(dx/17.f)),4,0xfce0);
    }
    else label(51,y+30,sad ? "^" : "w",night);
    for (int x : {24,68}) {
        int paw = y+53 + (busy && (t/125+x/40)%2 ? 5 : 0);
        frame.fillRoundRect(x,paw,21,14,6,night);
        frame.fillRoundRect(x+2,paw+2,17,11,5,cream);
    }
    // One new accessory per feeding milestone, saved in NVS.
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
    if (joy) {
        for (int i=0;i<3;i++) heart(12+i*43,28-int(((t-play.action)/30+i*9)%24),pink);
    }
    if (asleep) label(98,y-12,"z",mint);
}

void draw(uint32_t now, bool busy, bool eating, uint32_t rate) {
    bool asleep = ejected.load();
    const char *error = fault ? fault : ioError.load() ? "I/O ERROR" : nullptr;
    busy = busy && !asleep && !error;
    if (!asleep && !error && play.page!=Page::Pet) {
        if (play.page==Page::Stats) dashboard();
        else fishing(now);
        lcd.drawRGBBitmap(0,0,frame.getBuffer(),240,135);
        return;
    }
    uint16_t accent = error || (busy && eating) ? pink : mint;
    frame.fillScreen(night);
    cat(now, busy, eating, asleep, error);
    frame.fillRoundRect(112,10,122,115,12,0x2128);
    label(119,20,asleep?"MOCHI  /  ALBUM":"MOCHI  /  USB",accent,1);
    label(116,44,error ? error : asleep ? "NAP TIME" : play.happy ? "PURRR!" : !busy ? "READY" :
          eating ? "WRITING" : "READING",cream);
    char detail[32];
    if (error) strcpy(detail, "Check card / USB");
    else if (asleep) strcpy(detail, "JPG in /MOCHI");
    else if (busy) snprintf(detail,sizeof detail,"%lu KiB/s", (unsigned long)(rate/1024));
    else snprintf(detail,sizeof detail,"%.1f GiB total", RawSD::card.csd.capacity/2097152.0);
    if (!busy && !asleep && !error) {
        if (play.happy) strcpy(detail,"<3  THANK YOU!");
        else if (now/3500%3==1) strcpy(detail,"TAP: I/O   x2: PET");
        else if (now/3500%3==2) strcpy(detail,"HOLD: FISHING");
    }
    label(116,72,detail,accent,1);
    for (int i=0;i<9;i++) {
        int phase = (now/90)%9;
        bool lit = busy && i == (eating ? 8-phase : phase);
        frame.fillRoundRect(116+i*12,96,8,6,2,lit ? accent : 0x31eb);
    }
    char level[24];
    snprintf(level,sizeof level,"LV.%d  %llu MiB",1+(fedBytes>>20>=1)+(fedBytes>>20>=16)+(fedBytes>>20>=128),fedBytes>>20);
    label(119,109,!savedOK?"SAVE ERROR":asleep?"BOOT > WI-FI":level,cream,1);
    lcd.drawRGBBitmap(0,0,frame.getBuffer(),240,135);
}
}

namespace {
void checkpoint(bool force) {
    uint32_t t = millis();
    if (fedBytes == savedBytes || (!force && t-lastSave < 5000)) return;
    if (!force && t-lastMeal < 1500 && t-lastSave < 30000) return;
    lastSave = t;
    savedOK = pet.putULong64("fed", fedBytes) == sizeof(fedBytes);
    if (savedOK) savedBytes = fedBytes;
}

struct Photo {
    FsFile file;
    int width = 0, height = 0, dw = 0, dh = 0;
};

size_t readJpeg(void *ctx, size_t pos, uint8_t *buf, size_t n) {
    auto &f = static_cast<Photo *>(ctx)->file;
    if (pos >= f.fileSize()) return 0;
    n = std::min<size_t>(n, f.fileSize()-pos);
    if (!buf) return f.seekSet(pos+n) ? n : 0;
    if (f.curPosition() != pos && !f.seekSet(pos)) return 0;
    int got = f.read(buf,n);
    return got < 0 ? 0 : got;
}

bool paintJpeg(void *ctx, uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint8_t *rgb) {
    auto &p = *static_cast<Photo *>(ctx);
    if (!rgb) {
        if (p.width) return true;
        if (!w || !h || w > 8192 || h > 8192 || uint32_t(w)*h > 24000000) return false;
        p.width = w;
        p.height = h;
        float scale = std::min(240.f/w,135.f/h);
        p.dw = std::max(1,int(w*scale));
        p.dh = std::max(1,int(h*scale));
        return true;
    }
    if (!p.width || x+w>p.width || y+h>p.height) return false;
    // Map each output pixel to its source MCU, including partially filled edges.
    for (int j=(y*p.dh+p.height-1)/p.height; j*p.height<(y+h)*p.dh; ++j) {
        for (int i=(x*p.dw+p.width-1)/p.width; i*p.width<(x+w)*p.dw; ++i) {
            auto c = rgb+3*((j*p.height/p.dh-y)*w+i*p.width/p.dw-x);
            frame.drawPixel((240-p.dw)/2+i,(135-p.dh)/2+j,lcd.color565(c[0],c[1],c[2]));
        }
    }
    return true;
}

bool nextSlide() {
    static FsFile dir;
    if (!dir) dir = album.open("/MOCHI",O_RDONLY);
    if (!dir || !dir.isDir()) return false;
    bool wrapped = false;
    for (int count=0;count<128;count++) {
        Photo p;
        if (!p.file.openNext(&dir,O_RDONLY)) {
            if (wrapped) break;
            dir.rewind();
            wrapped = true;
            continue;
        }
        char name[256] = {};
        p.file.getName(name,sizeof(name));
        String path(name);
        path.toLowerCase();
        bool jpeg = !p.file.isDir() && name[0]!='.' && (path.endsWith(".jpg") || path.endsWith(".jpeg"));
        bool ok = false;
        if (jpeg && p.file.fileSize() <= 12*1024*1024) {
            frame.fillScreen(night);
            ok = esp_jpg_decode(p.file.fileSize(), JPG_SCALE_NONE, readJpeg, paintJpeg, &p)==ESP_OK && p.width;
        }
        p.file.close();
        if (ok) {
            lcd.drawRGBBitmap(0,0,frame.getBuffer(),240,135);
            ++slides;
            return true;
        }
        delay(1);
        if (jpeg) break;
    }
    return false;
}

void qr(esp_qrcode_handle_t code) {
    int n=esp_qrcode_get_size(code), size=130/(n+8);
    int margin=(134-n*size)/2;
    frame.fillRect(0,0,134,135,0xffff);
    for (int y=0;y<n;y++) for (int x=0;x<n;x++)
        if (esp_qrcode_get_module(code,x,y))
            frame.fillRect(margin+x*size,margin+y*size,size,size,0);
}

void showNetwork(bool joined) {
    frame.fillScreen(night);
    char text[100];
    if (joined) strcpy(text,"http://192.168.4.1/");
    else snprintf(text,sizeof text,"WIFI:T:WPA;S:%s;P:%s;;",ssid,wifiKey);
    auto cfg=ESP_QRCODE_CONFIG_DEFAULT();
    cfg.display_func=qr;
    esp_qrcode_generate(&cfg,text);
    label(140,10,joined ? "02 / OPEN" : "01 / JOIN",mint,1);
    label(140,32,ssid,cream,1);
    label(140,48,wifiKey,pink,1);
    label(140,73,"192.168.4.1",mint,1);
    label(140,90,"Login: tk",cream,1);
    label(140,106,pinCode,pink,1);
    lcd.drawRGBBitmap(0,0,frame.getBuffer(),240,135);
}

void startHotspot() {
    WiFi.persistent(false);
    WiFi.mode(WIFI_AP);
    snprintf(ssid,sizeof ssid,"Mochi-%04X",unsigned(ESP.getEfuseMac()&0xffff));
    snprintf(wifiKey,sizeof wifiKey,"%08X%04X",unsigned(esp_random()),unsigned(esp_random()&65535));
    snprintf(pinCode,sizeof pinCode,"%08u",unsigned(esp_random()%100000000));
    if (!WiFi.softAP(ssid,wifiKey,1,false,1)) {
        WiFi.mode(WIFI_OFF);
        fault="AP ERROR";
        return;
    }
    startMochiFiles(album,console,pinCode);
    hotspot=true;
    showNetwork(false);
}

// Probe authentication through the AP interface without joining another network.
std::atomic<bool> testing{false};
void probeServer(void *) {
    int status[2]={};
    for (int i=0;i<2;i++) {
        WiFiClient client;
        HTTPClient request;
        request.setTimeout(4000);
        request.begin(client,"http://192.168.4.1/");
        if (i) request.setAuthorization("tk",pinCode);
        status[i]=request.GET();
        request.end();
    }
    console.printf("guest=%d login=%d\n",status[0],status[1]);
    testing=false;
    vTaskDelete(nullptr);
}

void localLoop(uint32_t now) {
    static bool joined;
    static uint32_t nextPhoto;
    static bool photo;
    if (hotspot) {
        pollMochiFiles();
        bool connected = WiFi.softAPgetStationNum()>0;
        if (connected!=joined) showNetwork(joined=connected);
        delay(2);
        return;
    }
    if (!digitalRead(0)) {
        delay(60);
        if (!digitalRead(0)) startHotspot();
        return;
    }
    if (!nextPhoto || int32_t(now-nextPhoto)>=0) {
        photo=nextSlide();
        nextPhoto=millis()+(photo?7000:2000);
    }
    if (!photo) draw(now,false,false,0);
    delay(photo?20:80);
}
}

void mochiUploaded(size_t bytes) {
    fedBytes+=bytes;
    checkpoint(true);
}

void setup() {
    pinMode(0,INPUT_PULLUP);
    console.begin(115200);
    savedOK=pet.begin("mochi",false);
    if (savedOK) fedBytes=savedBytes=pet.getULong64("fed",0);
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
    done = xSemaphoreCreateBinary();
    if (done && xTaskCreatePinnedToCore(prefetch,"sd-ahead",4096,nullptr,4,&reader,1)!=pdPASS)
        reader = nullptr;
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
            std::lock_guard<std::mutex> lock(owner);
            seenHost = true;
            if (start && ejected.load()) return false;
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
    bootTime=millis();
    if (!USB.begin()) fault = "USB ERROR";
}

void loop() {
    static uint32_t sample, rate;
    static bool busy, eating;
    uint32_t now = millis(), elapsed = now - sample;
    if (USB) seenHost=true;
    bool powerOnly = !seenHost && now-bootTime>7000;
    if (elapsed >= 400 || (ejected && !localMode && !ioError)) {
        uint32_t r = reads.exchange(0), w = writes.exchange(0);
        sampleGraph(r,w,elapsed);
        fedBytes += w;
        if (w) lastMeal=now;
        busy = r || w;
        eating = w > 0;
        rate = elapsed ? uint64_t(eating ? w : r)*1000/elapsed : 0;
        sample = now;
    }
    if (!fault && !ioError && !localMode && (ejected || powerOnly)) {
        std::lock_guard<std::mutex> lock(owner);
        if (ejected || !seenHost) {
            drain();
            ejected=true;
            disk.mediaPresent(false);
            fedBytes+=writes.exchange(0);
            checkpoint(true);
            localMode=true;
            if (!album.begin(&blocks,false,1) && !album.begin(&blocks,false,0)) fault="CHECK FS";
            else if (!seenHost) startHotspot();
        }
    }
    checkpoint(false);
    static uint32_t simulatedStart;
    static bool simulated;
    // Avoid CDC bulk replies during MSC traffic. Coalesce diagnostic queries
    // while leaving the physical button and UI independent of the serial port.
    static int query;
    if (!console) query=0;
    if (console.available()) {
        int c=console.read();
        if (c=='[') { simulated=true; simulatedStart=now; }
        if (c==']') simulated=false;
        if (c=='p' || c=='?' || c=='i') query=c;
        if (c=='t' && hotspot && !testing.exchange(true)) {
            if (xTaskCreate(probeServer,"http-test",6144,nullptr,1,nullptr)!=pdPASS) testing=false;
        }
        if (c=='a' && localMode && !fault && !hotspot) startHotspot();
    }
    uint32_t lastTransfer = lastIO.load(std::memory_order_relaxed);
    if (query && (localMode || int32_t(now-lastTransfer) >= 750)) {
        int c=query;
        query=0;
        if (c=='p') console.printf("page=%d joy=%d combo=%u best=%u rx=%u tx=%u hit=%u rUs=%u wUs=%u\n",
            int(play.page),play.happy,play.streak,play.best,rx[55],tx[55],hitPercent,readUs,writeUs);
        if (c=='?') console.printf("fed=%llu saved=%llu local=%d slides=%lu ap=%d heap=%u err=%s\n",
            fedBytes,savedBytes,localMode,(unsigned long)slides,hotspot,ESP.getFreeHeap(),fault?fault:ioError?"io":"none");
        if (c=='i') {
            std::unique_lock<std::mutex> lock(owner, std::try_to_lock);
            if (!lock.owns_lock()) { query=c; return; }
            uint32_t r=calls, h=hits, rt=readTime, w=writeCalls, wt=writeTime, peak=slowest;
            calls=hits=readTime=writeCalls=writeTime=slowest=0;
            lock.unlock();
            console.printf("reads=%u hits=%u avgReadUs=%u writes=%u avgWriteUs=%u maxUs=%u\n",
                           r,h,r?rt/r:0,w,w?wt/w:0,peak);
        }
    }
    if (localMode && !fault) {
        localLoop(now);
        return;
    }
    if (now-simulatedStart>1800) simulated=false;
    if (!fault && !ioError && !ejected) play.tick(now,simulated || !digitalRead(0));
    static uint32_t lastFrame;
    static bool wasBusy;
    if (frame.getBuffer() && (!lastFrame || busy != wasBusy ||
        now-lastFrame >= (play.page==Page::Fishing ? 32u : play.happy || busy ? 48u : 70u))) {
        draw(now,busy,eating,rate);
        lastFrame = now;
        wasBusy = busy;
    }
    delay(10);
}
