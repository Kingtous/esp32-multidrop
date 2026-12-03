#include "display.h"
#include "mi_share_files.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <mbedtls/md5.h>
#include <ctype.h>
#include <algorithm>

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
        WiFiClientSecure tls;
        HTTPClient http;
        if (!open(tls, http, endpoint, id)) {
            return GetResult::ResponseFailed;
        }
        http.addHeader("Accept", "application/json");
        const int status = http.GET();
        logStatus("GET", endpoint, status, tls);
        if (status == HTTPC_ERROR_CONNECTION_REFUSED) {
            return GetResult::ConnectionFailed;
        }
        if (status != HTTP_CODE_OK) {
            return GetResult::ResponseFailed;
        }
        if (expected) {
            const int declared = http.getSize();
            log.printf("MiShare: file Content-Length %d, metadata %llu bytes\r\n",
                       declared, static_cast<unsigned long long>(*expected));
            if (declared >= 0 && uint64_t(declared) != *expected) {
                log.println("MiShare: phone reported conflicting file sizes");
                return GetResult::ResponseFailed;
            }
        }
        const int written = http.writeToStream(&sink);
        if (written < 0) {
            log.printf("MiShare: %s body failed (%d)\r\n", endpoint, written);
        }
        return written >= 0 ? GetResult::Ok : GetResult::ResponseFailed;
    }

    bool post(const char *endpoint, JsonDocument &data, Stream *response = nullptr) {
        WiFiClientSecure tls;
        HTTPClient http;
        if (!open(tls, http, endpoint, "")) {
            return false;
        }
        http.addHeader("Content-Type", "application/json");
        String body;
        serializeJson(data, body);
        http.addHeader("Accept", "application/json");
        const int status = http.POST(body);
        logStatus("POST", endpoint, status, tls);
        return status >= 200 && status < 300 &&
               (!response || http.writeToStream(response) >= 0);
    }

    void nextTask(uint16_t receiver, uint32_t task) {
        query = "?user=" + String(receiver) + "&task=" + String(task);
    }

private:
    bool open(WiFiClientSecure &tls, HTTPClient &http, const char *endpoint,
              const String &id) {
        // HyperOS serves a self-signed certificate on its temporary hotspot.
        tls.setInsecure();
        tls.setHandshakeTimeout(8);
        http.setConnectTimeout(5000);
        http.setTimeout(12000);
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
};

// Only the active MiShare receiver owns this buffer and the microSD file system.
uint8_t downloadBuffer[4096];

class Download : public Stream {
public:
    Download(Print &log, PhoneApi &api, JsonDocument &report, FsFile &file, uint64_t expected)
        : log(log), api(api), report(report), file(file), expected(expected),
          lastReport(millis()) {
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
        mbedtls_md5_update_ret(&md5, data, size);
        received += size;
        showReceiveProgress(received, expected);
        if (millis() - lastReport >= 2000) {
            // Each request refreshes the phone sender's ten-second idle timer.
            report["data"]["code"] = 4;
            report["data"]["cur"] = received;
            report["data"]["total"] = expected;
            api.post("report", report);
            lastReport = millis();
        }
        return size;
    }
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    void flush() override {}

    uint64_t receivedBytes() const { return received; }

    bool finish(char (&hex)[33]) {
        if (failed || received != expected || !flushBuffer()) {
            return false;
        }
        if (!file.sync()) {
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
        const size_t written = file.write(downloadBuffer, buffered);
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
    PhoneApi &api;
    JsonDocument &report;
    FsFile &file;
    uint64_t expected;
    uint64_t received = 0;
    uint64_t persisted = 0;
    size_t buffered = 0;
    uint32_t lastReport;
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
    const String temporary = stem + ".part";
    if (volume.exists(stem.c_str())) {
        return false;
    }

    JsonDocument report;
    report["status"] = 0;
    report["data"]["code"] = 3;
    report["data"]["id"] = id;
    report["data"]["dstname"] = name;
    report["data"]["dstpath"] = "/MultiDrop";
    api.post("report", report);

    FsFile file = volume.open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL);
    if (!file) {
        log.println("MiShare: cannot create temporary file on microSD");
        return false;
    }
    char digest[33];
    showScreen(Screen::Receive, name.substring(0, 33).c_str());
    showReceiveProgress(0, size);
    Download download(log, api, report, file, size);
    const uint32_t started = millis();
    const auto result = api.get("file", download, id, &size);
    log.printf("MiShare: received %llu/%llu file bytes\r\n",
               static_cast<unsigned long long>(download.receivedBytes()),
               static_cast<unsigned long long>(size));
    const bool received = result == GetResult::Ok && download.finish(digest);
    const bool closed = file.close();
    const char *expectedMd5 = info["md5"] | "";
    if (!received || !closed || (*expectedMd5 && strcasecmp(expectedMd5, digest)) ||
        !volume.rename(temporary.c_str(), stem.c_str())) {
        log.println("MiShare: file download, checksum or final save failed");
        volume.remove(temporary.c_str());
        return false;
    }

    report["data"]["code"] = 4;
    const uint32_t elapsed = std::max<uint32_t>(1, millis() - started);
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
    if (!volume.exists("/MultiDrop") && !volume.mkdir("/MultiDrop")) {
        log.println("MiShare: cannot create MultiDrop directory on microSD");
        return false;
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
