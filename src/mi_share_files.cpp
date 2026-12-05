#include "display.h"
#include "storage_guard.h"
#include "mi_share_files.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <mbedtls/md5.h>
/* mbedTLS 3.x (the ESP-IDF 5 framework the AirDrop environment builds against) dropped
   the "_ret" suffix: mbedtls_md5_starts_ret() became mbedtls_md5_starts(). Same function,
   same signature and same return value, so one spelling per version is all this needs --
   the other environments still build against IDF 4.4, where the old names are the only
   ones that exist. */
#if defined(MBEDTLS_VERSION_MAJOR) && MBEDTLS_VERSION_MAJOR >= 3
#define mbedtls_md5_starts_ret mbedtls_md5_starts
#define mbedtls_md5_update_ret mbedtls_md5_update
#define mbedtls_md5_finish_ret mbedtls_md5_finish
#endif
#include <ctype.h>
#include <algorithm>
#include <freertos/queue.h>
#include <freertos/semphr.h>

namespace {
class Metadata : public Stream {
public:
    String body;
    size_t write(uint8_t byte) override { return write(&byte, 1); }
    size_t write(const uint8_t *data, size_t size) override {
        if (size > 16384 - body.length()) {
            return 0;
        }
        return body.concat(reinterpret_cast<const char *>(data), size) ? size : 0;
    }
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    void flush() override {}
};

String safeName(const char *name) {
    String result;
    for (size_t i = 0; name[i] && result.length() < 80; ++i) {
        const unsigned char c = name[i];
        result += (isalnum(c) || c == '.' || c == '-' || c == '_') ? char(c) : '_';
    }
    return result.length() ? result : "file";
}

bool validId(const String &id) {
    if (!id.length() || id.length() > 64) {
        return false;
    }
    for (unsigned char c : id) {
        if (!isalnum(c) && c != '-' && c != '_' && c != '.') {
            return false;
        }
    }
    return true;
}

enum class GetResult { Ok, ConnectionFailed, ResponseFailed };
constexpr uint16_t FileReadTimeoutMs = 12000;
constexpr uint32_t ProgressReportIntervalMs = 4000;
// Only the active MiShare transfer uses this TLS read buffer.
uint8_t fileReadBuffer[4096];

class HttpRequest {
public:
    explicit HttpRequest(HTTPClient &http) : http(http) {}
    ~HttpRequest() { http.end(); }
    void closeConnection() { http.setReuse(false); }

private:
    HTTPClient &http;
};

struct NetworkTiming {
    uint32_t headersMs = 0;
    uint64_t readUs = 0;
    uint64_t idleUs = 0;
    bool measuredBody = false;
};

class PhoneApi {
public:
    PhoneApi(Print &log, IPAddress server, uint16_t receiver, uint16_t task)
        : log(log),
          query("?user=" + String(receiver) + "&task=" + String(task)) {
        setServer(server);
    }

    void setServer(IPAddress server) {
        base = "https://" + server.toString() + ":9999/api/1.0/";
    }

    GetResult get(const char *endpoint, Stream &sink, const String &id = "",
                  const uint64_t *expected = nullptr) {
        if (expected) {
            fileTiming = {};
        }
        const auto result = getOnce(endpoint, sink, id, expected);
        if (expected && result == GetResult::ConnectionFailed) {
            // A stale keep-alive socket can close between fileinfo and file.
            log.println("MiShare: reopening HTTPS connection before retrying file");
            transferTls.stop();
            delay(200);
            return getOnce(endpoint, sink, id, expected);
        }
        return result;
    }

    const NetworkTiming &timing() const { return fileTiming; }

    bool post(const char *endpoint, JsonDocument &data, Stream *response = nullptr) {
        return postOn(transferTls, transferHttp, endpoint, data, response, true);
    }

    bool postProgress(JsonDocument &data) {
        // The file response occupies the transfer connection while it is streaming.
        return postOn(progressTls, progressHttp, "report", data, nullptr, true);
    }

    void nextTask(uint16_t receiver, uint32_t task) {
        query = "?user=" + String(receiver) + "&task=" + String(task);
    }

private:
    GetResult getOnce(const char *endpoint, Stream &sink, const String &id,
                      const uint64_t *expected) {
        auto &http = transferHttp;
        auto &tls = transferTls;
        if (!open(tls, http, endpoint, id, true)) {
            return GetResult::ResponseFailed;
        }
        HttpRequest request(http);
        http.addHeader("Accept", "application/json");
        if (expected) {
            const char *headers[] = {"Transfer-Encoding"};
            http.collectHeaders(headers, 1);
        }
        const uint32_t started = millis();
        const int status = http.GET();
        if (expected) {
            fileTiming.headersMs += millis() - started;
        }
        logStatus("GET", endpoint, status, tls);
        if (status != HTTP_CODE_OK) {
            request.closeConnection();
            return status == HTTPC_ERROR_CONNECTION_REFUSED ||
                   status == HTTPC_ERROR_SEND_HEADER_FAILED ||
                   status == HTTPC_ERROR_CONNECTION_LOST ||
                   status == HTTPC_ERROR_NO_HTTP_SERVER
                ? GetResult::ConnectionFailed : GetResult::ResponseFailed;
        }
        if (expected) {
            const int declared = http.getSize();
            log.printf("MiShare: file Content-Length %d, metadata %llu bytes\r\n",
                       declared, static_cast<unsigned long long>(*expected));
            if (declared >= 0 && uint64_t(declared) != *expected) {
                log.println("MiShare: phone reported conflicting file sizes");
                request.closeConnection();
                return GetResult::ResponseFailed;
            }
            const String encoding = http.header("Transfer-Encoding");
            if (declared >= 0 && (encoding.isEmpty() || encoding.equalsIgnoreCase("identity"))) {
                const auto result = readFileBody(tls, sink, uint64_t(declared));
                if (result != GetResult::Ok) {
                    request.closeConnection();
                }
                return result;
            }
        }
        const int written = http.writeToStream(&sink);
        if (written < 0) {
            log.printf("MiShare: %s body failed (%d)\r\n", endpoint, written);
            request.closeConnection();
            return GetResult::ResponseFailed;
        }
        return GetResult::Ok;
    }

    bool postOn(WiFiClientSecure &tls, HTTPClient &http, const char *endpoint,
                JsonDocument &data, Stream *response, bool reuse) {
        if (!open(tls, http, endpoint, "", reuse)) {
            return false;
        }
        HttpRequest request(http);
        http.addHeader("Content-Type", "application/json");
        http.addHeader("Accept", "application/json");
        String body;
        serializeJson(data, body);
        const int status = http.POST(body);
        logStatus("POST", endpoint, status, tls);
        if (status < 200 || status >= 300) {
            request.closeConnection();
            return false;
        }
        Metadata ignored;
        if (http.writeToStream(response ? response : &ignored) < 0) {
            request.closeConnection();
            return false;
        }
        return true;
    }

    GetResult readFileBody(WiFiClientSecure &tls, Stream &sink, uint64_t remaining) {
        uint32_t lastData = millis();
        fileTiming.measuredBody = true;
        while (remaining) {
            const size_t requested = std::min<uint64_t>(remaining, sizeof(fileReadBuffer));
            const uint32_t readStarted = micros();
            const int bytes = tls.read(fileReadBuffer, requested);
            fileTiming.readUs += micros() - readStarted;
            if (bytes > 0) {
                if (sink.write(fileReadBuffer, bytes) != size_t(bytes)) {
                    return GetResult::ResponseFailed;
                }
                remaining -= bytes;
                lastData = millis();
            } else if (!tls.connected() || millis() - lastData >= FileReadTimeoutMs) {
                log.printf("MiShare: TLS body ended early (%llu bytes still expected)\r\n",
                           static_cast<unsigned long long>(remaining));
                return GetResult::ResponseFailed;
            } else {
                const uint32_t idleStarted = micros();
                delay(1);
                fileTiming.idleUs += micros() - idleStarted;
            }
        }
        return GetResult::Ok;
    }

    bool open(WiFiClientSecure &tls, HTTPClient &http, const char *endpoint,
              const String &id, bool reuse) {
        // HyperOS serves a self-signed certificate on its temporary hotspot.
        tls.setInsecure();
        tls.setHandshakeTimeout(8);
        http.setConnectTimeout(5000);
        http.setTimeout(FileReadTimeoutMs);
        http.setReuse(reuse);
        return http.begin(tls, base + endpoint + query + (id.length() ? "&id=" + id : ""));
    }

    void logStatus(const char *method, const char *endpoint, int status,
                   WiFiClientSecure &tls) {
        log.printf("MiShare: %s %s -> HTTP %d\r\n", method, endpoint, status);
        if (status < 0) {
            char error[128] = {};
            const int code = tls.lastError(error, sizeof(error));
            log.printf("MiShare: %s; TLS %d %s\r\n",
                       HTTPClient::errorToString(status).c_str(), code, error);
        }
    }

    Print &log;
    String base;
    String query;
    WiFiClientSecure transferTls;
    HTTPClient transferHttp;
    WiFiClientSecure progressTls;
    HTTPClient progressHttp;
    NetworkTiming fileTiming;
};

class ProgressReporter {
public:
    ProgressReporter(PhoneApi &api, const JsonDocument &initial, uint64_t total)
        : api(api), report(initial), lastReport(millis()) {
        report["data"]["code"] = 4;
        report["data"]["total"] = total;
        latest = xQueueCreate(1, sizeof(uint64_t));
        finished = xSemaphoreCreateBinary();
        if (latest && finished) {
            const uint64_t zero = 0;
            xQueueOverwrite(latest, &zero);
            xTaskCreatePinnedToCore(run, "mishare-report", 8192, this,
                                    tskIDLE_PRIORITY + 1, &task, 1 - xPortGetCoreID());
        }
    }

    ~ProgressReporter() {
        stop();
        if (latest) {
            vQueueDelete(latest);
        }
        if (finished) {
            vSemaphoreDelete(finished);
        }
    }

    void update(uint64_t bytes) {
        if (task) {
            xQueueOverwrite(latest, &bytes);
        } else if (millis() - lastReport >= ProgressReportIntervalMs) {
            send(bytes);
        }
    }

    void stop() {
        if (task) {
            xTaskNotifyGive(task);
            xSemaphoreTake(finished, portMAX_DELAY);
            task = nullptr;
        }
    }

    uint32_t elapsedMs() const { return reportMs; }
    bool asynchronous() const { return task != nullptr; }

private:
    static void run(void *context) {
        auto &self = *static_cast<ProgressReporter *>(context);
        // Refresh the sender's idle timer even if no body bytes arrived recently.
        while (!ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(ProgressReportIntervalMs))) {
            uint64_t bytes = 0;
            xQueuePeek(self.latest, &bytes, 0);
            self.send(bytes);
        }
        xSemaphoreGive(self.finished);
        vTaskDelete(nullptr);
    }

    void send(uint64_t bytes) {
        report["data"]["cur"] = bytes;
        lastReport = millis();
        api.postProgress(report);
        reportMs += millis() - lastReport;
    }

    PhoneApi &api;
    JsonDocument report;
    QueueHandle_t latest = nullptr;
    SemaphoreHandle_t finished = nullptr;
    TaskHandle_t task = nullptr;
    uint32_t lastReport;
    uint32_t reportMs = 0;
};

// Only the active MiShare receiver owns this buffer.
uint8_t downloadBuffer[4096];

class Download : public Stream {
public:
    Download(Print &log, ProgressReporter &progress, FsFile &file, uint64_t expected)
        : log(log), progress(progress), file(file), expected(expected) {
        mbedtls_md5_init(&md5);
        mbedtls_md5_starts_ret(&md5);
    }
    ~Download() override { mbedtls_md5_free(&md5); }

    size_t write(uint8_t byte) override { return write(&byte, 1); }
    size_t write(const uint8_t *data, size_t size) override {
        if (failed) {
            return 0;
        }
        if (size > expected - received) {
            log.printf("MiShare: file exceeded metadata size at %llu bytes\r\n",
                       static_cast<unsigned long long>(received));
            failed = true;
            return 0;
        }
        for (size_t copied = 0; copied < size;) {
            const size_t count = std::min(size - copied, sizeof(downloadBuffer) - buffered);
            memcpy(downloadBuffer + buffered, data + copied, count);
            buffered += count;
            copied += count;
            if (buffered == sizeof(downloadBuffer) && !flushBuffer()) {
                return 0;
            }
        }
        const uint32_t hashStarted = micros();
        mbedtls_md5_update_ret(&md5, data, size);
        hashUs += micros() - hashStarted;
        received += size;
        const uint32_t screenStarted = micros();
        showReceiveProgress(received, expected);
        screenUs += micros() - screenStarted;
        progress.update(received);
        return size;
    }
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    void flush() override {}

    uint64_t receivedBytes() const { return received; }
    uint32_t cardWriteMs() const { return (writeMicros + 500) / 1000; }
    uint32_t hashMs() const { return (hashUs + 500) / 1000; }
    uint32_t screenMs() const { return (screenUs + 500) / 1000; }

    bool finish(char (&hex)[33]) {
        if (failed || received != expected || !flushBuffer()) {
            return false;
        }
        const uint32_t started = micros();
        bool synced;
        {
            StorageGuard lock(storageMutex());
            synced = file.sync();
        }
        writeMicros += micros() - started;
        if (!synced) {
            log.printf("MiShare: microSD sync failed, SdFat error 0x%02x\r\n",
                       unsigned(file.getError()));
            return false;
        }
        uint8_t bytes[16];
        mbedtls_md5_finish_ret(&md5, bytes);
        for (size_t i = 0; i < sizeof(bytes); ++i) {
            snprintf(hex + 2 * i, 3, "%02x", unsigned(bytes[i]));
        }
        return true;
    }

private:
    bool flushBuffer() {
        if (!buffered) {
            return true;
        }
        const uint32_t started = micros();
        size_t written;
        {
            StorageGuard lock(storageMutex());
            written = file.write(downloadBuffer, buffered);
        }
        writeMicros += micros() - started;
        if (written != buffered) {
            log.printf("MiShare: microSD write failed at %llu bytes, wrote %u/%u, SdFat error 0x%02x\r\n",
                       static_cast<unsigned long long>(persisted), unsigned(written),
                       unsigned(buffered), unsigned(file.getError()));
            failed = true;
            return false;
        }
        persisted += written;
        buffered = 0;
        return true;
    }

    Print &log;
    ProgressReporter &progress;
    FsFile &file;
    uint64_t expected;
    uint64_t received = 0;
    uint64_t persisted = 0;
    size_t buffered = 0;
    uint64_t writeMicros = 0;
    uint64_t hashUs = 0;
    uint64_t screenUs = 0;
    bool failed = false;
    mbedtls_md5_context md5;
};

bool saveFile(Print &log, PhoneApi &api, FsVolume &volume, JsonObjectConst info) {
    const String id = info["id"].as<String>();
    if (!validId(id) || !info["size"].is<uint64_t>()) {
        log.println("MiShare: file metadata has invalid id or size");
        return false;
    }
    const uint64_t size = info["size"].as<uint64_t>();
    const String name = safeName(info["name"] | "file");
    char prefix[9];
    snprintf(prefix, sizeof(prefix), "%08lx", static_cast<unsigned long>(esp_random()));
    const String stem = String("/MultiDrop/") + prefix + '_' + name;
    const String temporary = String("/MultiDrop/.multidrop-rx-") + prefix;
    {
        StorageGuard lock(storageMutex());
        if (volume.exists(stem.c_str())) {
            return false;
        }
    }

    JsonDocument report;
    report["status"] = 0;
    report["data"]["code"] = 3;
    report["data"]["id"] = id;
    report["data"]["dstname"] = name;
    report["data"]["dstpath"] = "/MultiDrop";
    api.post("report", report);

    FsFile file;
    {
        StorageGuard lock(storageMutex());
        file = volume.open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL);
    }
    if (!file) {
        log.println("MiShare: cannot create temporary file on microSD");
        return false;
    }
    char digest[33];
    showScreen(Screen::Receive, name.substring(0, 33).c_str());
    showReceiveProgress(0, size);
    ProgressReporter progress(api, report, size);
    const bool asynchronous = progress.asynchronous();
    Download download(log, progress, file, size);
    const uint32_t started = millis();
    const auto result = api.get("file", download, id, &size);
    progress.stop();
    log.printf("MiShare: received %llu/%llu file bytes\r\n",
               static_cast<unsigned long long>(download.receivedBytes()),
               static_cast<unsigned long long>(size));
    const bool received = result == GetResult::Ok && download.finish(digest);
    const char *expectedMd5 = info["md5"] | "";
    {
        StorageGuard lock(storageMutex());
        const bool closed = file.close();
        if (!received || !closed || (*expectedMd5 && strcasecmp(expectedMd5, digest)) ||
            volume.exists(stem.c_str()) || !volume.rename(temporary.c_str(), stem.c_str())) {
            log.println("MiShare: file download, checksum or final save failed");
            volume.remove(temporary.c_str());
            return false;
        }
    }

    report["data"]["code"] = 4;
    const uint32_t elapsed = std::max<uint32_t>(1, millis() - started);
    const auto &network = api.timing();
    log.printf("MiShare: file timing GET headers %lu ms, microSD %lu ms, progress HTTPS %lu ms (%s), screen %lu ms, MD5 %lu ms\r\n",
               static_cast<unsigned long>(network.headersMs),
               static_cast<unsigned long>(download.cardWriteMs()),
               static_cast<unsigned long>(progress.elapsedMs()),
               asynchronous ? "parallel" : "inline",
               static_cast<unsigned long>(download.screenMs()),
               static_cast<unsigned long>(download.hashMs()));
    if (network.measuredBody) {
        log.printf("MiShare: file body TLS read %llu ms, waiting for data %llu ms\r\n",
                   static_cast<unsigned long long>((network.readUs + 500) / 1000),
                   static_cast<unsigned long long>((network.idleUs + 500) / 1000));
    }
    report["data"]["cur"] = size;
    report["data"]["total"] = size;
    api.post("report", report);
    report["data"].remove("cur");
    report["data"].remove("total");
    report["data"]["code"] = 5;
    report["data"]["md5"] = digest;
    report["data"]["dstpath"] = stem;
    log.printf("MiShare: saved %s, %llu bytes in %lu ms (%llu KiB/s)\r\n",
               stem.c_str(), static_cast<unsigned long long>(size),
               static_cast<unsigned long>(elapsed),
               static_cast<unsigned long long>(size * 1000 / elapsed / 1024));
    return api.post("fileverify", report);
}
}

bool pullMiShareFiles(Print &log, FsVolume &volume, IPAddress server, IPAddress alternate,
                      uint16_t receiver, uint16_t task) {
    {
        StorageGuard lock(storageMutex());
        if (!volume.exists("/MultiDrop") && !volume.mkdir("/MultiDrop")) {
            log.println("MiShare: cannot create MultiDrop directory on microSD");
            return false;
        }
    }
    PhoneApi api(log, server, receiver, task);
    for (unsigned batch = 0; batch < 16; ++batch) {
        Metadata metadata;
        JsonDocument info;
        auto fetched = api.get("fileinfo", metadata);
        if (batch == 0 && fetched == GetResult::ConnectionFailed &&
            alternate != IPAddress() && alternate != server) {
            log.printf("MiShare: retry fileinfo at advertised HTTPS host %s:9999\r\n",
                       alternate.toString().c_str());
            api.setServer(alternate);
            fetched = api.get("fileinfo", metadata);
        }
        if (fetched != GetResult::Ok) {
            return false;
        }
        const auto error = deserializeJson(info, metadata.body);
        if (error) {
            log.printf("MiShare: fileinfo JSON failed: %s\r\n", error.c_str());
            return false;
        }
        const int status = info["status"] | 0;
        if (status != 0) {
            log.printf("MiShare: phone rejected fileinfo with status %d\r\n", status);
            return false;
        }
        const auto files = info["data"].as<JsonArrayConst>();
        if (!files.size()) {
            log.println("MiShare: phone returned no file metadata");
            return false;
        }
        for (JsonObjectConst file : files) {
            if (!saveFile(log, api, volume, file)) {
                return false;
            }
        }

        JsonDocument done;
        done["status"] = 0;
        done["data"].to<JsonObject>();
        Metadata response;
        if (!api.post("taskcomplete", done, &response)) {
            return false;
        }
        JsonDocument result;
        if (response.body.isEmpty()) {
            return true;
        }
        if (deserializeJson(result, response.body)) {
            return false;
        }
        const String next = result["data"]["nexttaskid"].as<String>();
        if (!next.length() || next == "null" || next == "0") {
            return true;
        }
        if (!validId(next) || next.length() > 10 ||
            next.indexOf('.') >= 0 || strspn(next.c_str(), "0123456789") != next.length()) {
            return false;
        }
        api.nextTask(receiver, strtoul(next.c_str(), nullptr, 10));
    }
    return false;
}
