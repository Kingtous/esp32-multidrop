#ifdef MULTIDROP_NATIVE_AIRDROP

#include "native_airdrop.h"
#include "airdrop_cpio.h"
#include "storage_guard.h"

#include <ESP32Drop.h>
#include <algorithm>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <mbedtls/platform.h>
#include <cstring>
#include <vector>

namespace {
constexpr char Directory[] = "/AirDrop";
constexpr size_t MaxEntries = 256;
FsVolume *volume;
Print *console;

void *tlsCalloc(size_t count, size_t size) {
    void *memory = heap_caps_calloc(count, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return memory ? memory : heap_caps_calloc(count, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

void logMemory(const char *stage) {
    constexpr uint32_t Internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    console->printf("AirDrop heap %s: internal=%lu largest=%lu psram=%lu\r\n", stage,
                    static_cast<unsigned long>(heap_caps_get_free_size(Internal)),
                    static_cast<unsigned long>(heap_caps_get_largest_free_block(Internal)),
                    static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
}

struct StagedFile {
    String destination;
    String temporary;
    uint64_t bytes = 0;
};
std::vector<StagedFile> staged;
FsFile file;

int openFile(const char *path, uint32_t mode) {
    if ((mode & 0170000) != 0100000) {
        return 0;
    }
    if (staged.size() >= MaxEntries) {
        return 507;
    }
    const char *slash = strrchr(path, '/');
    String filename(slash ? slash + 1 : path);
    if (filename.length() > 180) {
        filename = "";
    }
    for (unsigned index = 0; index < filename.length(); ++index) {
        const unsigned char ch = filename[index];
        if (ch < 32 || ch == 127 || strchr("/\\:*?\"<>|", ch)) {
            filename.setCharAt(index, '_');
        }
    }
    filename.trim();
    while (filename.endsWith(".")) {
        filename.remove(filename.length() - 1);
    }
    if (filename.isEmpty()) {
        filename = "file";
    }
    char prefix[9];
    snprintf(prefix, sizeof(prefix), "%08lx", static_cast<unsigned long>(esp_random()));
    StagedFile entry{String(Directory) + "/" + prefix + "_" + filename,
                     String(Directory) + "/.multidrop-rx-" + prefix};
    {
        StorageGuard lock(storageMutex());
        if (volume->exists(entry.destination.c_str())) {
            return 507;
        }
        file = volume->open(entry.temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL);
    }
    if (!file) {
        console->println("AirDrop: cannot create temporary file");
        return 507;
    }
    staged.push_back(std::move(entry));
    return 0;
}

int writeFile(const uint8_t *data, size_t size) {
    if (!file) {
        return 0;
    }
    while (size) {
        const size_t count = std::min<size_t>(4096, size);
        StorageGuard lock(storageMutex());
        if (file.write(data, count) != count) {
            return 507;
        }
        staged.back().bytes += count;
        data += count;
        size -= count;
    }
    return 0;
}

int closeFile() {
    StorageGuard lock(storageMutex());
    if (!file) {
        return 0;
    }
    const bool synced = file.sync();
    const bool closed = file.close();
    return synced && closed ? 0 : 507;
}

AirDropCpio parser(openFile, writeFile, closeFile);

int beginArchive() {
    parser = AirDropCpio(openFile, writeFile, closeFile);
    return 0;
}

int writeArchive(const uint8_t *data, size_t size) {
    return parser.push(data, size);
}

int finishArchive(bool received) {
    int status = received && parser.complete() && !staged.empty() ? 0 : 400;
    {
        StorageGuard lock(storageMutex());
        if (file) {
            file.close();
        }
        size_t committed = 0;
        if (!status) {
            for (const auto &entry : staged) {
                if (volume->exists(entry.destination.c_str()) ||
                    !volume->rename(entry.temporary.c_str(), entry.destination.c_str())) {
                    status = 507;
                    break;
                }
                ++committed;
            }
        }
        if (status) {
            for (size_t i = 0; i < staged.size(); ++i) {
                volume->remove((i < committed ? staged[i].destination : staged[i].temporary).c_str());
            }
        }
    }
    if (!status) {
        for (const auto &entry : staged) {
            console->printf("AirDrop: saved %s (%llu bytes)\r\n", entry.destination.c_str(),
                            static_cast<unsigned long long>(entry.bytes));
        }
    } else {
        console->printf("AirDrop: discarded incomplete archive (HTTP %d)\r\n", status);
    }
    staged.clear();
    return status;
}

const AdArchiveSink archiveSink{beginArchive, writeArchive, finishArchive};

void receiveFiles(void *) {
    const int allocator = mbedtls_platform_set_calloc_free(tlsCalloc, heap_caps_free);
    if (allocator != 0) {
        console->printf("AirDrop: TLS allocator startup failed (%d)\r\n", allocator);
        vTaskDelete(nullptr);
        return;
    }
    logMemory("before AWDL");
    const esp_err_t link = awdl_begin();
    if (link == ESP_OK) {
        logMemory("after AWDL");
        ad_on_archive_stream(&archiveSink);
        const int listener = ad_begin("MultiDrop", 0);
        if (listener == 0) {
            console->println("AirDrop: MultiDrop listening on AWDL");
            uint32_t lastStatus = millis() - 5000;
            for (;;) {
                char line[192];
                for (unsigned i = 0; i < 16 && awdl_diag_read_line(line, sizeof(line)); ++i) {
                    console->print(line);
                }
                for (unsigned i = 0; i < 8 && ad_diag_read_line(line, sizeof(line)); ++i) {
                    console->print(line);
                }
                delay(100);
                if (millis() - lastStatus < 5000) {
                    continue;
                }
                lastStatus = millis();
                AwdlStatus linkStatus{};
                AwdlDiag linkDiagnostics{};
                AdStatus receiverStatus{};
                awdl_status_read(&linkStatus);
                awdl_diag_read(&linkDiagnostics, false);
                ad_stats_read(&receiverStatus);
                console->printf("AirDrop: peers=%ld master=%u lock=%u ch6=%04x mif=%lu "
                                "mdns=%lu reply=%lu syn8770=%lu synPair=%lu/%lu synOther=%lu:%u "
                                "tcp=%lu tls=%lu discover=%lu\r\n",
                                static_cast<long>(linkStatus.peers),
                                unsigned(linkStatus.have_master), unsigned(linkStatus.locked),
                                unsigned(linkStatus.ch6_mask),
                                static_cast<unsigned long>(linkStatus.mif_sent),
                                static_cast<unsigned long>(receiverStatus.query_seen),
                                static_cast<unsigned long>(receiverStatus.resp_tx),
                                static_cast<unsigned long>(receiverStatus.syn_airdrop),
                                static_cast<unsigned long>(receiverStatus.syn_pair1),
                                static_cast<unsigned long>(receiverStatus.syn_pair2),
                                static_cast<unsigned long>(receiverStatus.syn_other),
                                unsigned(receiverStatus.syn_other_port),
                                static_cast<unsigned long>(receiverStatus.tcp_accept),
                                static_cast<unsigned long>(receiverStatus.tls_ok),
                                static_cast<unsigned long>(receiverStatus.discover_ok));
                console->printf("AirDrop netif: idx=%d tlsReady=%u cert=%s ecCrt=%d ecKey=%d "
                                "listen=%u errno=%d ndp=%lu rx=%lu tx=%lu sent=%lu drop=%lu "
                                "txerr=%lu:%ld ack=%lu fail=%lu\r\n",
                                awdl_netif_index(), unsigned(receiverStatus.tls_ready),
                                receiverStatus.tls_alg ? receiverStatus.tls_alg : "none",
                                receiverStatus.ec_crt_err, receiverStatus.ec_key_err,
                                unsigned(receiverStatus.listening), receiverStatus.listener_errno,
                                static_cast<unsigned long>(linkDiagnostics.ns_to_us),
                                static_cast<unsigned long>(linkDiagnostics.netif_rx),
                                static_cast<unsigned long>(linkDiagnostics.netif_tx),
                                static_cast<unsigned long>(linkDiagnostics.netif_tx_sent),
                                static_cast<unsigned long>(linkDiagnostics.netif_txq_drop),
                                static_cast<unsigned long>(linkDiagnostics.netif_tx_err),
                                static_cast<long>(linkDiagnostics.netif_tx_last_err),
                                static_cast<unsigned long>(linkDiagnostics.txdone_ucast_ok),
                                static_cast<unsigned long>(linkDiagnostics.txdone_ucast_fail));
                if (!receiverStatus.tls_ready) {
                    logMemory("TLS pending");
                }
            }
        } else {
            console->printf("AirDrop: listener startup failed (%d)\r\n", listener);
            awdl_end();
        }
    } else {
        console->printf("AirDrop: AWDL startup failed (%s)\r\n", esp_err_to_name(link));
    }
    vTaskDelete(nullptr);
}
}

bool startNativeAirDrop(Print &log, FsVolume &storage) {
    console = &log;
    volume = &storage;
    if (!psramFound()) {
        log.println("AirDrop: PSRAM not available");
        return false;
    }
    {
        StorageGuard lock(storageMutex());
        FsFile directory = volume->open(Directory, O_RDONLY);
        const bool ready = directory ? directory.isDir() : volume->mkdir(Directory);
        if (directory) {
            directory.close();
        }
        if (!ready) {
            log.println("AirDrop: cannot prepare /AirDrop on microSD");
            return false;
        }
    }
    if (xTaskCreate(receiveFiles, "airdrop-start", 8192, nullptr, tskIDLE_PRIORITY + 1,
                    nullptr) == pdPASS) {
        return true;
    }
    log.println("AirDrop: cannot start file worker");
    return false;
}

#endif
