#include "wlan_files.h"
#include "display.h"
#include "storage_guard.h"
#include "usb_network.h"

#include <WebServer.h>
#include <Preferences.h>
#include <detail/RequestHandler.h>
#include <WiFi.h>
#include <esp_system.h>
#include <cstring>

namespace {
constexpr uint16_t Port = 80;
constexpr char User[] = "tk";
constexpr char DefaultAccessCode[] = "1234";
constexpr char ConfigPath[] = "/WLAN.txt";
constexpr char ConfigStage[] = "/.multidrop-upload-wlan-new";
constexpr char ConfigBackup[] = "/.multidrop-upload-wlan-old";
constexpr char TempPrefix[] = ".multidrop-upload-";
WebServer server(Port);
FsVolume *volume;
Print *serialLog;
String ssid;
String password;
bool wlanPending;
bool usbMode;
char accessCode[9];
bool accessCodeChanged;
char actionToken[17];
bool listening;
IPAddress lastAddress;
uint8_t fileBuffer[4096];

struct Upload {
    FsFile file;
    String destination;
    String temporary;
    String directory;
    uint32_t started = 0;
    size_t bytes = 0;
    int error = 400;
    bool complete = false;
} upload;

bool readLine(FsFile &file, String &line, size_t maxBytes) {
    while (true) {
        const int byte = file.read();
        if (byte < 0) {
            return !line.isEmpty();
        }
        if (byte == '\n') {
            return true;
        }
        if (byte == '\r') {
            return file.read() == '\n';
        }
        if (byte == 0 || line.length() >= maxBytes || !line.concat(char(byte))) {
            return false;
        }
    }
}

bool safeName(const String &name) {
    if (name.isEmpty() || name.length() > 255 || name.startsWith(" ") ||
        name.endsWith(" ") || name.endsWith(".") ||
        name.substring(0, sizeof(TempPrefix) - 1).equalsIgnoreCase(TempPrefix) ||
        name.substring(0, sizeof(".multidrop-rx-") - 1).equalsIgnoreCase(".multidrop-rx-") || name.equalsIgnoreCase("WLAN.txt")) {
        return false;
    }
    for (unsigned char c : name) {
        if (c < 32 || c == 127 || strchr("/\\:*?\"<>|", c)) {
            return false;
        }
    }
    return true;
}

bool safePath(const String &path) {
    if (!path.startsWith("/") || path.length() > 768) {
        return false;
    }
    if (path == "/") {
        return true;
    }
    if (path.endsWith("/")) {
        return false;
    }
    for (unsigned start = 1; start < path.length();) {
        int slash = path.indexOf('/', start);
        if (slash < 0) {
            slash = path.length();
        }
        if (!safeName(path.substring(start, slash))) {
            return false;
        }
        start = slash + 1;
    }
    return true;
}

String childPath(const String &folder, const String &name) {
    return folder == "/" ? "/" + name : folder + "/" + name;
}

String urlEncode(const String &value) {
    constexpr char Hex[] = "0123456789ABCDEF";
    String encoded;
    encoded.reserve(value.length() * 3);
    for (unsigned char c : value) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.') {
            encoded += char(c);
        } else {
            encoded += '%';
            encoded += Hex[c >> 4];
            encoded += Hex[c & 15];
        }
    }
    return encoded;
}

String htmlEscape(const String &value) {
    String out;
    for (char c : value) {
        switch (c) {
            case '&': out += F("&amp;"); break;
            case '<': out += F("&lt;"); break;
            case '>': out += F("&gt;"); break;
            case '"': out += F("&quot;"); break;
            case '\'': out += F("&#39;"); break;
            default: out += c;
        }
    }
    return out;
}

bool authenticated() {
    if (server.authenticate(User, accessCode)) {
        return true;
    }
    server.requestAuthentication(BASIC_AUTH, "MultiDrop");
    return false;
}

bool allowChange() {
    if (!authenticated()) {
        return false;
    }
    if (server.arg("token") != actionToken) {
        server.send(403, "text/plain", "Invalid action token");
        return false;
    }
    return true;
}

void redirectTo(const String &folder) {
    server.sendHeader("Location", "/?dir=" + urlEncode(folder));
    server.send(303, "text/plain", "");
}

constexpr char PageStart[] PROGMEM = R"HTML(<!doctype html><html lang="en"><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>MultiDrop Files</title>
<style>
:root{color-scheme:dark;font:16px system-ui;background:#101521;color:#eef4ff}
body{max-width:56rem;margin:2rem auto;padding:0 1rem}h1{margin:.3rem 0 1rem}
a{color:#91e5ff}strong{color:#ff8cb0}code{overflow-wrap:anywhere}
section,table{border:1px solid #304258;border-radius:.6rem;background:#172230}
section{padding:1rem;display:flex;flex-wrap:wrap;gap:1rem}table{margin-top:1rem;width:100%;border-spacing:0}
th,td{text-align:left;padding:.65rem;border-bottom:1px solid #304258}td:first-child{overflow-wrap:anywhere}
button,input{font:inherit}button{background:#294458;color:#eef4ff;border:0;border-radius:.3rem;padding:.35rem .65rem}
form{margin:0}td form{display:inline}footer{margin-top:1rem;color:#adbac9}
</style><header><strong>MultiDrop</strong><h1>TF card files</h1></header><main>)HTML";

void showWlanSettings() {
    if (!authenticated()) {
        return;
    }
    server.sendHeader("Cache-Control", "no-store");
    server.sendHeader("X-Frame-Options", "DENY");
    server.setContentLength(CONTENT_LENGTH_UNKNOWN);
    server.send(200, "text/html; charset=utf-8", "");
    server.sendContent_P(PageStart);
    server.sendContent("<p><a href=\"/\">Back to files</a></p>");
#ifdef MULTIDROP_NATIVE_AIRDROP
    server.sendContent("<h2>AirDrop</h2><p>Wi-Fi is reserved for direct AirDrop reception. "
                       "Use the USB network to manage files.</p>");
#else
    String configured;
    bool pending;
    {
        StorageGuard lock(storageMutex());
        configured = ssid;
        pending = wlanPending;
    }
    String status = configured.isEmpty() ? "No Wi-Fi configured" : "Waiting for Wi-Fi";
    if (pending) {
        status = "Applying settings";
    } else if (!configured.isEmpty() && WiFi.status() == WL_CONNECTED &&
               WiFi.SSID() == configured) {
        status = "Connected &middot; " + WiFi.localIP().toString();
    }
    server.sendContent("<h2>Wi-Fi settings</h2><p>" + status +
                       "</p><section><form method=post action=\"/wifi\">"
                       "<input type=hidden name=token value=\"" + actionToken +
                       "\"><p><label>Network name <input name=ssid required maxlength=32 value=\"" +
                       htmlEscape(configured) + "\"></label></p>"
                       "<p><label>Password <input type=password name=password maxlength=64 "
                       "autocomplete=new-password></label></p>"
                       "<p>Enter the password again when saving. Leave it empty for an open network.</p>"
                       "<button>Save and connect</button></form></section>");
#endif
    server.sendContent(String("<h2>Web access code</h2><section><form method=post action=\"/access-code\">"
                       "<input type=hidden name=token value=\"") + actionToken +
                       "\"><label>New code <input name=code type=password inputmode=numeric "
                       "pattern=\"[0-9]{4,8}\" minlength=4 maxlength=8 required "
                       "autocomplete=new-password></label> <button>Change code</button>"
                       "<p>Use 4 to 8 digits. Sign in again after saving.</p></form></section></main></html>");
    server.sendContent("");
}

bool validAccessCode(const String &code) {
    return code.length() >= 4 && code.length() <= 8 &&
           strspn(code.c_str(), "0123456789") == code.length();
}

void saveAccessCode() {
    if (!allowChange()) {
        return;
    }
    const String code = server.arg("code");
    if (!validAccessCode(code)) {
        server.send(400, "text/plain", "Access code must contain 4 to 8 digits");
        return;
    }
    Preferences preferences;
    if (!preferences.begin("multidrop", false) || preferences.putString("web-code", code) != code.length()) {
        server.send(500, "text/plain", "Could not save the access code");
        return;
    }
    {
        StorageGuard lock(storageMutex());
        strlcpy(accessCode, code.c_str(), sizeof(accessCode));
        accessCodeChanged = true;
    }
    server.sendHeader("Location", "/wifi");
    server.send(303, "text/plain", "");
}

bool validCredentialLine(const String &value) {
    return strlen(value.c_str()) == value.length() &&
           value.indexOf('\r') < 0 && value.indexOf('\n') < 0;
}

bool saveWlanConfig(const String &networkName, const String &key) {
    StorageGuard lock(storageMutex());
    FsFile staged = volume->open(ConfigStage, O_WRONLY | O_CREAT | O_TRUNC);
    if (!staged) {
        return false;
    }
    const String contents = networkName + "\n" + key + "\n";
    const bool written = staged.write(contents.c_str(), contents.length()) == contents.length() &&
                         staged.sync();
    const bool closed = staged.close();
    if (!written || !closed) {
        return false;
    }
    if (volume->exists(ConfigPath)) {
        if ((volume->exists(ConfigBackup) && !volume->remove(ConfigBackup)) ||
            !volume->rename(ConfigPath, ConfigBackup)) {
            return false;
        }
    }
    if (!volume->rename(ConfigStage, ConfigPath)) {
        if (volume->exists(ConfigBackup)) {
            volume->rename(ConfigBackup, ConfigPath);
        }
        return false;
    }
    if (volume->exists(ConfigBackup)) {
        volume->remove(ConfigBackup);
    }
    ssid = networkName;
    password = key;
    wlanPending = true;
    return true;
}

void saveWlanSettings() {
    if (!allowChange()) {
        return;
    }
    const String networkName = server.arg("ssid");
    const String key = server.arg("password");
    bool validKey = key.isEmpty() || (key.length() >= 8 && key.length() <= 63);
    if (key.length() == 64) {
        validKey = strspn(key.c_str(), "0123456789abcdefABCDEF") == 64;
    }
    if (!server.hasArg("password") || networkName.isEmpty() || networkName.length() > 32 ||
        !validCredentialLine(networkName) || networkName.startsWith("\xef\xbb\xbf") ||
        !validCredentialLine(key) || !validKey) {
        server.send(400, "text/plain", "Invalid SSID or Wi-Fi password");
    } else if (!saveWlanConfig(networkName, key)) {
        server.send(507, "text/plain", "Could not save Wi-Fi settings to TF card");
    } else {
        server.sendHeader("Location", "/wifi");
        server.send(303, "text/plain", "");
    }
}

String actionUrl(const char *route, const char *parameter, const String &value) {
    return String(route) + "?token=" + actionToken + "&amp;" + parameter + "=" + urlEncode(value);
}

void showDirectory() {
    if (!authenticated()) {
        return;
    }
    const String folder = server.hasArg("dir") ? server.arg("dir") : String("/");
    if (!safePath(folder)) {
        server.send(400, "text/plain", "Invalid folder");
        return;
    }
    FsFile dir;
    {
        StorageGuard lock(storageMutex());
        dir = volume->open(folder.c_str(), O_RDONLY);
    }
    if (!dir || !dir.isDir()) {
        server.send(404, "text/plain", "Folder not found");
        return;
    }

    server.sendHeader("Cache-Control", "no-store");
    server.sendHeader("X-Content-Type-Options", "nosniff");
    server.sendHeader("X-Frame-Options", "DENY");
    server.setContentLength(CONTENT_LENGTH_UNKNOWN);
    server.send(200, "text/html; charset=utf-8", "");
    server.sendContent_P(PageStart);
#ifdef MOCHI_USB
    server.sendContent("<p>Mochi &middot; Add JPEG photos to /MOCHI for the slideshow.</p>");
#else
    server.sendContent("<p><a href=\"/wifi\">Wi-Fi settings</a></p>");
#endif
    const int slash = folder.lastIndexOf('/');
    if (folder != "/") {
        const String parent = slash > 0 ? folder.substring(0, slash) : String("/");
        server.sendContent("<p><a href=\"/?dir=" + urlEncode(parent) + "\">Up one folder</a></p>");
    }
    server.sendContent("<p><code>" + htmlEscape(folder) + "</code></p><section>");
    server.sendContent("<form id=upload data-dir=\"" + urlEncode(folder) +
                       "\" data-token=\"" + actionToken +
                       "\"><input aria-label=\"Choose file\" type=file required> "
                       "<button>Upload</button> <output aria-live=polite></output></form>");
    server.sendContent_P(PSTR(R"HTML(<script>
document.getElementById('upload').addEventListener('submit', async event => {
  event.preventDefault();
  const form = event.target;
  const file = form.querySelector('input').files[0];
  const button = form.querySelector('button');
  const status = form.querySelector('output');
  button.disabled = true;
  status.textContent = 'Uploading…';
  try {
    const response = await fetch('/upload', {
      method: 'POST',
      headers: {
        'Content-Type': 'application/octet-stream',
        'X-MultiDrop-Token': form.dataset.token,
        'X-MultiDrop-Dir': form.dataset.dir,
        'X-MultiDrop-Name': encodeURIComponent(file.name)
      },
      body: file
    });
    if (!response.ok) throw new Error(await response.text());
    location.reload();
  } catch (error) {
    status.textContent = error.message;
  } finally {
    button.disabled = false;
  }
});
</script>)HTML"));
    server.sendContent("<form method=post action=\"" + actionUrl("/mkdir", "dir", folder) +
                       "\"><input aria-label=\"Folder name\" name=name required maxlength=80 "
                       "placeholder=\"Folder name\"> <button>New folder</button></form></section>");
    server.sendContent("<table><thead><tr><th>Name</th><th>Bytes</th><th>Action</th></tr></thead><tbody>");

    char name[256];
    while (server.client().connected()) {
        bool directory;
        uint64_t fileSize;
        {
            StorageGuard lock(storageMutex());
            FsFile entry;
            if (!entry.openNext(&dir, O_RDONLY)) {
                break;
            }
            name[0] = 0;
            entry.getName(name, sizeof(name));
            directory = entry.isDir();
            fileSize = entry.fileSize();
            entry.close();
        }
        if (safeName(name)) {
            const String path = childPath(folder, name);
            char size[24];
            snprintf(size, sizeof(size), "%llu", static_cast<unsigned long long>(fileSize));
            String row = "<tr><td><a href=\"";
            row += directory ? "/?dir=" : "/download?path=";
            row += urlEncode(path) + "\">" + htmlEscape(name) + (directory ? "/" : "") +
                   "</a></td><td>" + (directory ? "—" : size) + "</td><td>";
            row += "<form method=post action=\"" + actionUrl("/delete", "path", path) +
                   "\" onsubmit=\"return confirm('Delete this item?')\"><button>Delete</button></form>";
            row += "</td></tr>";
            server.sendContent(row);
        }
        delay(0);
    }
    {
        StorageGuard lock(storageMutex());
        dir.close();
    }
    server.sendContent("</tbody></table></main>");
    server.sendContent("");
}

void logRate(const char *action, uint64_t size, uint32_t started) {
    const uint32_t millisUsed = millis() - started;
    const uint64_t rate = millisUsed ? size * 1000 / millisUsed / 1024 : 0;
    serialLog->printf("WLAN: %s %llu bytes in %lu ms (%llu KiB/s)\r\n", action,
                      static_cast<unsigned long long>(size),
                      static_cast<unsigned long>(millisUsed),
                      static_cast<unsigned long long>(rate));
}

void downloadFile() {
    if (!authenticated()) {
        return;
    }
    const String path = server.arg("path");
    if (!safePath(path) || path == "/") {
        server.send(400, "text/plain", "Invalid file");
        return;
    }
    FsFile file;
    bool found;
    uint64_t size = 0;
    {
        StorageGuard lock(storageMutex());
        file = volume->open(path.c_str(), O_RDONLY);
        found = file && !file.isDir();
        if (found) {
            size = file.fileSize();
        }
        if (file && (!found || size > SIZE_MAX)) {
            file.close();
        }
    }
    if (!found) {
        server.send(404, "text/plain", "File not found");
        return;
    }
    if (size > SIZE_MAX) {
        server.send(413, "text/plain", "File exceeds the HTTP size limit");
        return;
    }
    server.sendHeader("Content-Disposition", "attachment; filename*=UTF-8''" +
                      urlEncode(path.substring(path.lastIndexOf('/') + 1)));
    server.sendHeader("Cache-Control", "no-store");
    server.sendHeader("X-Content-Type-Options", "nosniff");
    server.setContentLength(size_t(size));
    server.send(200, "application/octet-stream", "");
    auto client = server.client();
    const uint32_t started = millis();
    uint64_t total = 0;
    while (total < size && client.connected()) {
        int count;
        {
            StorageGuard lock(storageMutex());
            count = file.read(fileBuffer, sizeof(fileBuffer));
        }
        if (count <= 0) {
            break;
        }
        const size_t sent = client.write(fileBuffer, count);
        total += sent;
        if (sent != size_t(count)) {
            break;
        }
        delay(0);
    }
    {
        StorageGuard lock(storageMutex());
        file.close();
    }
    if (total != size) {
        client.stop();
    }
    logRate(total == size ? "downloaded" : "download interrupted", total, started);
}

void discardUpload() {
    if (upload.file) {
        upload.file.close();
    }
    if (!upload.temporary.isEmpty()) {
        volume->remove(upload.temporary.c_str());
        upload.temporary = "";
    }
}

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

String decodeUploadHeader(const String &value) {
    String decoded;
    for (unsigned i = 0; i < value.length(); ++i) {
        char c = value[i];
        if (c == '%') {
            if (i + 2 >= value.length()) return {};
            const int high = hexDigit(value[++i]);
            const int low = hexDigit(value[++i]);
            if (high < 0 || low < 0) return {};
            c = char(high * 16 + low);
        }
        if (!c || !decoded.concat(c)) return {};
    }
    return decoded;
}

void uploadData(const HTTPRaw &part) {
    StorageGuard lock(storageMutex());
    switch (part.status) {
        case RAW_START: {
            discardUpload();
            upload.complete = false;
            upload.error = 400;
            if (!server.authenticate(User, accessCode) ||
                server.header("X-MultiDrop-Token") != actionToken) {
                upload.error = 403;
                return;
            }
            upload.directory = decodeUploadHeader(server.header("X-MultiDrop-Dir"));
            const String filename = decodeUploadHeader(server.header("X-MultiDrop-Name"));
            upload.destination = childPath(upload.directory, filename);
            if (!safePath(upload.directory) || !safeName(filename) ||
                !safePath(upload.destination)) {
                return;
            }
            FsFile parent = volume->open(upload.directory.c_str(), O_RDONLY);
            if (!parent || !parent.isDir()) {
                upload.error = 404;
                return;
            }
            parent.close();
            if (volume->exists(upload.destination.c_str())) {
                upload.error = 409;
                return;
            }
            char tempName[40];
            snprintf(tempName, sizeof(tempName), "%s%08lx", TempPrefix,
                     static_cast<unsigned long>(esp_random()));
            const String temp = childPath(upload.directory, tempName);
            upload.file = volume->open(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL);
            if (!upload.file) {
                upload.error = 507;
                return;
            }
            upload.temporary = temp;
            upload.started = millis();
            upload.error = 0;
            return;
        }
        case RAW_WRITE:
            if (!upload.error && upload.file.write(part.buf, part.currentSize) != part.currentSize) {
                upload.error = 507;
                discardUpload();
            }
            return;
        case RAW_END:
            if (!upload.error) {
                upload.bytes = part.totalSize;
                upload.complete = upload.file.fileSize() == upload.bytes && upload.file.sync();
                if (!upload.file.close() || !upload.complete) {
                    upload.error = 507;
                    discardUpload();
                }
            }
            return;
        case RAW_ABORTED:
            upload.error = 400;
            discardUpload();
            return;
        default:
            return;
    }
}

void finishUpload() {
    StorageGuard lock(storageMutex());
    if (!authenticated()) {
        discardUpload();
        return;
    }
    if (upload.error || !upload.complete) {
        discardUpload();
        server.send(upload.error ? upload.error : 400, "text/plain",
                    upload.error == 409 ? "A file with that name already exists" : "Upload failed");
        return;
    }
    if (volume->exists(upload.destination.c_str()) ||
        !volume->rename(upload.temporary.c_str(), upload.destination.c_str())) {
        discardUpload();
        server.send(409, "text/plain", "Cannot save the uploaded file");
        return;
    }
    upload.temporary = "";
    upload.complete = false;
#ifdef MOCHI_USB
    mochiUploaded(upload.bytes);
#endif
    logRate("uploaded", upload.bytes, upload.started);
    server.send(201, "text/plain", "");
}

class FileUploadHandler : public RequestHandler {
#ifdef MULTIDROP_NATIVE_AIRDROP
    bool canHandle(WebServer &, HTTPMethod method, const String &uri) override {
#else
    bool canHandle(HTTPMethod method, String uri) override {
#endif
        return method == HTTP_POST && uri == "/upload";
    }
#ifdef MULTIDROP_NATIVE_AIRDROP
    bool canRaw(WebServer &, const String &uri) override {
#else
    bool canRaw(String uri) override {
#endif
        return uri == "/upload";
    }
#ifdef MULTIDROP_NATIVE_AIRDROP
    void raw(WebServer &, const String &, HTTPRaw &part) override {
#else
    void raw(WebServer &, String, HTTPRaw &part) override {
#endif
        uploadData(part);
    }
#ifdef MULTIDROP_NATIVE_AIRDROP
    bool handle(WebServer &, HTTPMethod, const String &) override {
#else
    bool handle(WebServer &, HTTPMethod, String) override {
#endif
        finishUpload();
        return true;
    }
};

void makeDirectory() {
    StorageGuard lock(storageMutex());
    if (!allowChange()) {
        return;
    }
    const String folder = server.arg("dir");
    const String name = server.arg("name");
    const String path = childPath(folder, name);
    if (!safePath(folder) || !safeName(name) || !safePath(path)) {
        server.send(400, "text/plain", "Invalid folder name");
    } else if (volume->exists(path.c_str()) || !volume->mkdir(path.c_str(), false)) {
        server.send(409, "text/plain", "Cannot create this folder");
    } else {
        redirectTo(folder);
    }
}

void deleteItem() {
    StorageGuard lock(storageMutex());
    if (!allowChange()) {
        return;
    }
    const String path = server.arg("path");
    if (!safePath(path) || path == "/") {
        server.send(400, "text/plain", "Invalid file or folder");
        return;
    }
    FsFile file = volume->open(path.c_str(), O_RDONLY);
    if (!file) {
        server.send(404, "text/plain", "Item not found");
        return;
    }
    const bool directory = file.isDir();
    file.close();
    if (!(directory ? volume->rmdir(path.c_str()) : volume->remove(path.c_str()))) {
        server.send(409, "text/plain", "Cannot delete this item. A folder must be empty");
        return;
    }
    const int slash = path.lastIndexOf('/');
    redirectTo(slash > 0 ? path.substring(0, slash) : String("/"));
}
}

static void registerFileRoutes() {
    const uint32_t tokenHigh = esp_random();
    const uint32_t tokenLow = esp_random();
    snprintf(actionToken, sizeof(actionToken), "%08lx%08lx",
             static_cast<unsigned long>(tokenHigh), static_cast<unsigned long>(tokenLow));
    server.on("/", HTTP_GET, showDirectory);
    server.on("/download", HTTP_GET, downloadFile);
    const char *uploadHeaders[] = {"X-MultiDrop-Token", "X-MultiDrop-Dir", "X-MultiDrop-Name"};
    server.collectHeaders(uploadHeaders, 3);
    server.addHandler(new FileUploadHandler());
    server.on("/mkdir", HTTP_POST, makeDirectory);
    server.on("/delete", HTTP_POST, deleteItem);
}

#ifdef MOCHI_USB
void startMochiFiles(FsVolume &files, Print &log, const char *code) {
    volume = &files;
    serialLog = &log;
    strlcpy(accessCode, code, sizeof(accessCode));
    registerFileRoutes();
    server.begin();
}

void pollMochiFiles() { server.handleClient(); }
#else
bool startWlanFiles(FsVolume &files, FsBlockDevice &card, Print &log, bool usbNetwork) {
    volume = &files;
    serialLog = &log;
    usbMode = usbNetwork;
    if (!volume->begin(&card, false, 1) && !volume->begin(&card, false, 0)) {
        return false;
    }

    if (!volume->exists(ConfigPath) && volume->exists(ConfigBackup)) {
        volume->rename(ConfigBackup, ConfigPath);
    }
    FsFile config = volume->open(volume->exists(ConfigPath) ? ConfigPath : ConfigBackup, O_RDONLY);
    const bool valid = config && !config.isDir() &&
                       readLine(config, ssid, 35) && readLine(config, password, 64);
    if (config) {
        config.close();
    }
    if (ssid.startsWith("\xef\xbb\xbf")) {
        ssid.remove(0, 3);
    }
    if (!valid || ssid.isEmpty() || ssid.length() > 32) {
        ssid = "";
        password = "";
        if (!usbNetwork) {
            volume->end();
            return false;
        }
    }

    {
        Preferences preferences;
        const String saved = preferences.begin("multidrop", true)
                                 ? preferences.getString("web-code") : String();
        strlcpy(accessCode, validAccessCode(saved) ? saved.c_str() : DefaultAccessCode,
                sizeof(accessCode));
    }
    registerFileRoutes();
    server.on("/wifi", HTTP_GET, showWlanSettings);
#ifndef MULTIDROP_NATIVE_AIRDROP
    server.on("/wifi", HTTP_POST, saveWlanSettings);
#endif
    server.on("/access-code", HTTP_POST, saveAccessCode);
    if (usbNetwork) {
        server.begin();
        if (xTaskCreate([](void *) {
                for (;;) {
                    server.handleClient();
                    vTaskDelay(pdMS_TO_TICKS(2));
                }
            }, "usb-files", 8192, nullptr, 1, nullptr) != pdPASS) {
            server.stop();
            volume->end();
            return false;
        }
        showUsbFileAccess();
    }
#ifndef MULTIDROP_NATIVE_AIRDROP
    if (!ssid.isEmpty()) {
        resumeWlanFiles();
        if (usbNetwork) {
            showUsbFileAccess();
        }
    }
#endif
    return true;
}

void showUsbFileAccess() {
    char code[sizeof(accessCode)];
    {
        StorageGuard lock(storageMutex());
        memcpy(code, accessCode, sizeof(code));
        accessCodeChanged = false;
    }
    showWlanAccess(UsbNetworkAddress, Port, code);
}

void resumeWlanFiles() {
    String networkName;
    String key;
    {
        StorageGuard lock(storageMutex());
        wlanPending = false;
        networkName = ssid;
        key = password;
    }
    if (networkName.isEmpty()) {
        return;
    }
    WiFi.persistent(false);
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(false);
    WiFi.disconnect();
    WiFi.setAutoReconnect(true);
    WiFi.begin(networkName.c_str(), key.c_str());
    if (!usbMode) {
        showScreen(Screen::Wlan, "Connecting to router...");
    }
    serialLog->println("WLAN: connecting to configured network");
}

void applyWlanSettings() {
    bool reconnect;
    bool refreshCode;
    {
        StorageGuard lock(storageMutex());
        reconnect = wlanPending;
        refreshCode = accessCodeChanged;
        accessCodeChanged = false;
    }
    if (reconnect) {
        resumeWlanFiles();
    }
    if (refreshCode) {
        if (usbMode) {
            showUsbFileAccess();
        } else if (listening) {
            showWlanAccess(lastAddress.toString().c_str(), Port, accessCode);
        }
    }
}

void pauseWlanFiles() {
    if (listening) {
        server.stop();
        listening = false;
    }
    lastAddress = IPAddress();
    discardUpload();
    WiFi.setAutoReconnect(false);
    WiFi.disconnect(true);
}

void pollWlanFiles() {
    applyWlanSettings();
    if (WiFi.status() != WL_CONNECTED) {
        if (listening) {
            server.stop();
            listening = false;
            showScreen(Screen::Wlan, "Reconnecting to router...");
        }
        return;
    }

    const IPAddress address = WiFi.localIP();
    if (!listening || address != lastAddress) {
        if (listening) {
            server.stop();
        }
        server.begin();
        listening = true;
        lastAddress = address;
        const String host = address.toString();
        showWlanAccess(host.c_str(), Port, accessCode);
        serialLog->printf("WLAN: http://%s:%u (user %s, code on LCD)\r\n", host.c_str(), Port, User);
    }
    server.handleClient();
}

#endif
