#include "display.h"
#include "mi_share_files.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <mbedtls/md5.h>
#include <ctype.h>

namespace {
class Download : public Stream {
public:
    Download(FsFile &file, uint64_t expected) : file(file), expected(expected) {
        mbedtls_md5_init(&md5);
        mbedtls_md5_starts_ret(&md5);
    }
    ~Download() { mbedtls_md5_free(&md5); }

    size_t write(uint8_t byte) override { return write(&byte, 1); }
    size_t write(const uint8_t *data, size_t size) override {
        if (size > expected - received || file.write(data, size) != size) {
            return 0;
        }
        mbedtls_md5_update_ret(&md5, data, size);
        received += size;
        showReceiveProgress(received, expected);
        return size;
    }
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    void flush() override {}

    bool finish(char (&hex)[33]) {
        if (received != expected || !file.sync()) {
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
    FsFile &file;
    uint64_t expected;
    uint64_t received = 0;
    mbedtls_md5_context md5;
};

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

class PhoneApi {
public:
    PhoneApi(IPAddress server, uint16_t receiver, uint16_t task)
        : base("https://" + server.toString() + ":9999/api/1.0/"),
          query("?user=" + String(receiver) + "&task=" + String(task)) {}

    bool get(const char *endpoint, Stream &sink, const String &id = "") {
        WiFiClientSecure tls;
        HTTPClient http;
        if (!open(tls, http, endpoint, id)) {
            return false;
        }
        return http.GET() == HTTP_CODE_OK && http.writeToStream(&sink) >= 0;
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
        const int status = http.POST(body);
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

    String base;
    String query;
};

bool saveFile(Print &log, PhoneApi &api, FsVolume &volume, JsonObjectConst info) {
    const String id = info["id"].as<String>();
    if (!validId(id) || !info["size"].is<uint64_t>()) {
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
        return false;
    }
    char digest[33];
    showScreen(Screen::Receive, name.substring(0, 33).c_str());
    showReceiveProgress(0, size);
    Download download(file, size);
    const bool received = api.get("file", download, id) && download.finish(digest);
    const bool closed = file.close();
    const char *expectedMd5 = info["md5"] | "";
    if (!received || !closed || (*expectedMd5 && strcasecmp(expectedMd5, digest)) ||
        !volume.rename(temporary.c_str(), stem.c_str())) {
        volume.remove(temporary.c_str());
        return false;
    }

    report["data"]["code"] = 4;
    report["data"]["cur"] = size;
    report["data"]["total"] = size;
    api.post("report", report);
    report["data"].remove("cur");
    report["data"].remove("total");
    report["data"]["code"] = 5;
    report["data"]["md5"] = digest;
    report["data"]["dstpath"] = stem;
    log.printf("MiShare: saved %s\r\n", stem.c_str());
    return api.post("fileverify", report);
}
}

bool pullMiShareFiles(Print &log, FsVolume &volume, IPAddress server,
                      uint16_t receiver, uint16_t task) {
    if (!volume.exists("/MultiDrop") && !volume.mkdir("/MultiDrop")) {
        return false;
    }
    PhoneApi api(server, receiver, task);
    for (unsigned batch = 0; batch < 16; ++batch) {
        Metadata metadata;
        JsonDocument info;
        if (!api.get("fileinfo", metadata) || deserializeJson(info, metadata.body)) {
            return false;
        }
        const auto files = info["data"].as<JsonArrayConst>();
        if (!files.size()) {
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
