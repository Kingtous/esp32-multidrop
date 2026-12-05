#ifdef MULTIDROP_NATIVE_AIRDROP

#include "native_airdrop.h"
#include "airdrop_cpio.h"
#include "display.h"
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
            for (auto &entry : staged) {
                const bool exists = volume->exists(entry.destination.c_str());
                const bool moved = !exists &&
                    volume->rename(entry.temporary.c_str(), entry.destination.c_str());
                if (!moved) {
                    /* WHY, IN ONE LINE. ExFAT's rename is "create the new name, then delete
                     * the old entry", so three unrelated causes all surface here as one
                     * false: the destination already exists; the name cannot be
                     * represented on the volume (a component over the limit, or bytes that
                     * will not convert to UTF-16); or the directory has no room for another
                     * entry. Printing the paths, their lengths and the free space tells
                     * those apart; "507" on its own does not.
                     *
                     * THE BYTES ARE KEPT REGARDLESS. The archive arrived whole and every
                     * file is already on the card under its temporary name -- throwing
                     * that away because the final name was refused loses a transfer that
                     * succeeded. A short unique name is tried instead, and only if THAT
                     * fails is the archive discarded. */
                    console->printf("AirDrop: rename failed '%s' (%u) -> '%s' (%u) exists=%d "
                                    "free=%ld/%lu clusters\r\n",
                                    entry.temporary.c_str(), unsigned(entry.temporary.length()),
                                    entry.destination.c_str(), unsigned(entry.destination.length()),
                                    int(exists), long(volume->freeClusterCount()),
                                    static_cast<unsigned long>(volume->clusterCount()));
                    char fallback[48];
                    snprintf(fallback, sizeof(fallback), "%s/rx-%08lx", Directory,
                             static_cast<unsigned long>(esp_random()));
                    if (volume->rename(entry.temporary.c_str(), fallback)) {
                        console->printf("AirDrop: kept as %s instead\r\n", fallback);
                        entry.destination = fallback;
                        ++committed;
                        continue;
                    }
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

/* The radio is not always ours: the mode manager hands it to the MiShare stack for a
   window every cycle. Everything diagnostic below must therefore survive the link going
   away and coming back, and must not print a page of counters about a radio that is not
   running. */
volatile bool radioOn = false;
bool radioStopping = false;

void diagnosticsTask(void *) {
    uint32_t lastStatus = millis() - 5000;
    for (;;) {
        delay(100);
        if (!radioOn) {
            /* Not our window: drain nothing (there is nothing new) and make sure the
               first report after the radio comes back is immediate. */
            lastStatus = millis() - 5000;
            continue;
        }
        {
            char line[192];
            for (unsigned i = 0; i < 16 && awdl_diag_read_line(line, sizeof(line)); ++i) {
                console->print(line);
            }
            for (unsigned i = 0; i < 8 && ad_diag_read_line(line, sizeof(line)); ++i) {
                console->print(line);
            }
        }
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
                        "tcp=%lu tls=%lu discover=%lu rxB=%lu/%lu\r\n",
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
                        static_cast<unsigned long>(receiverStatus.discover_ok),
                        /* Body bytes this transfer has received, and the size the
                           sender declared. The difference between two status lines
                           five seconds apart IS the link's throughput -- the one
                           number that says whether "slow" is the radio or the card. */
                        static_cast<unsigned long>(receiverStatus.rx_bytes),
                        static_cast<unsigned long>(receiverStatus.rx_total));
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
        /* WHY THE PEER LIST IS EMPTY, which is what "No People Found" on the phone
         * actually reports. That list is built at the AWDL layer from the
         * service_response TLVs in every MIF action frame -- mDNS only resolves a
         * candidate the sender already has -- so "the phone cannot see us" and
         * "we are not sending well-timed MIFs" are the same statement.
         *
         * psf= is whether the gauge got the samples it needs at all, subskip= whether
         * the action frames we heard were the wrong subtype to feed it, gskip= how many
         * it refused, ch6src= where the availability mask came from (1 = the elected
         * peer's chanseq, 2 = the measured fallback).
         *
         * The gauge line is the other half: locked=0 means our transmissions are not
         * aligned to the peer's channel-6 slots, so most of everything we send is missed.
         * That is a delay, not a fault -- it looks like the tile taking a long time to
         * appear and then working. */
        console->printf("AirDrop rx: data=%lu ucast=%lu svc=%lu adrp=%lu ns=%lu "
                        "mdns=%lu icmp=%lu other=%lu act=%lu psf=%lu mifSync=%lu subskip=%lu "
                        "gskip=%lu ch6src=%u\r\n",
                        static_cast<unsigned long>(linkDiagnostics.data_any),
                        static_cast<unsigned long>(linkDiagnostics.data_ucast),
                        static_cast<unsigned long>(linkDiagnostics.v6_svc),
                        static_cast<unsigned long>(linkDiagnostics.v6_adrp),
                        static_cast<unsigned long>(linkDiagnostics.v6_ns),
                        static_cast<unsigned long>(linkDiagnostics.v6_mdns),
                        static_cast<unsigned long>(linkDiagnostics.v6_icmp),
                        static_cast<unsigned long>(linkDiagnostics.v6_other),
                        static_cast<unsigned long>(linkDiagnostics.act),
                        static_cast<unsigned long>(linkDiagnostics.psf_seen),
                        static_cast<unsigned long>(linkDiagnostics.mif_sync),
                        static_cast<unsigned long>(linkDiagnostics.psf_subtype_skip),
                        static_cast<unsigned long>(linkDiagnostics.gauge_skip),
                        unsigned(linkDiagnostics.ch6_src));
        AwdlGaugeStatus gauge{};
        awdl_gauge_status_read(&gauge);
        console->printf("AirDrop gauge: locked=%d health=%d awfix=%lu suff=%lu "
                        "veto=%lu sick=%lu reacq=%lu quar=%lu alarm=%lu active=%d "
                        "rebase=%lu\r\n",
                        gauge.locked, gauge.health,
                        static_cast<unsigned long>(gauge.n_awfix),
                        static_cast<unsigned long>(gauge.n_suff),
                        static_cast<unsigned long>(gauge.n_veto),
                        static_cast<unsigned long>(gauge.n_sick),
                        static_cast<unsigned long>(gauge.n_reacq),
                        static_cast<unsigned long>(gauge.n_quar),
                        static_cast<unsigned long>(gauge.n_alarm),
                        gauge.n_active,
                        static_cast<unsigned long>(gauge.rebase_total));
    }
}
}

/* Bring the AirDrop radio up. Idempotent, because the mode manager calls it once per
 * cycle and a cycle that failed halfway must not leak a half-started link. */
bool startAirDropRadio() {
    if (radioStopping && !stopAirDropRadio()) {
        return false;
    }
    if (radioOn) {
        return true;
    }
    const int allocator = mbedtls_platform_set_calloc_free(tlsCalloc, heap_caps_free);
    if (allocator != 0) {
        console->printf("AirDrop: TLS allocator startup failed (%d)\r\n", allocator);
        return false;
    }
    logMemory("before AWDL");
    const esp_err_t link = awdl_begin();
    if (link != ESP_OK) {
        console->printf("AirDrop: AWDL startup failed (%s)\r\n", esp_err_to_name(link));
        return false;
    }
    logMemory("after AWDL");
    ad_on_archive_stream(&archiveSink);
    const int listener = ad_begin("MultiDrop", 0);
    if (listener != 0) {
        console->printf("AirDrop: listener startup failed (%d)\r\n", listener);
        logMemory("listener failed");   /* the largest block is the number that matters */
        radioStopping = awdl_end() != ESP_OK;
        return false;
    }
    radioOn = true;
    console->println("AirDrop: MultiDrop listening on AWDL");
    logMemory("after listener");
    return true;
}

/* Hand the radio back. ad_end() FIRST: the listener's sockets live on the netif that
 * awdl_end() is about to destroy.
 *
 * The return value is load-bearing. awdl_end() fails when a task did not acknowledge the
 * stop, and it then frees NOTHING -- so a caller that went ahead and started the BLE stack
 * would be doing it on top of a link that never left, with the memory that decision assumed
 * still spoken for. A failed teardown is a skipped cycle, not a warning. */
bool stopAirDropRadio() {
    if (!radioOn && !radioStopping) {
        return true;
    }
    radioStopping = true;
    radioOn = false;
    const int ad = ad_end();
    if (ad != 0) {
        console->printf("AirDrop: listener teardown pending (ad_end=%d)\r\n", ad);
        return false;
    }
    const esp_err_t awdl = awdl_end();
    radioStopping = awdl != ESP_OK;
    console->printf("AirDrop: radio released (ad_end=%d awdl=%s, internal=%lu)\r\n",
                    ad, esp_err_to_name(awdl),
                    static_cast<unsigned long>(esp_get_free_internal_heap_size()));
    return ad == 0 && awdl == ESP_OK;
}

/* THE SCREEN IN AIRDROP MODE. Nothing drove it: setup() painted one static screen and
 * loop() only ran applyWlanSettings(), so a transfer in progress looked exactly like an
 * idle badge -- and the one thing a person watching a slow AWDL link needs is the byte
 * count moving.
 *
 * Everything here comes from ad_stats_read(), the public status, and the state machine is
 * deliberately small: receive while rx_active, then report the last outcome once, then go
 * back to advertising that we are discoverable. The SDK's own idea of "receiving" already
 * carries a freshness check (AD_RX_STALL_MS), so a sender that goes silent puts the badge
 * back to Discoverable on its own rather than leaving it frozen mid-bar. */
void pollNativeAirDropDisplay() {
    static uint32_t lastPoll = 0, reportedUpload = 0, reportedError = 0, outcomeAt = 0;
    static bool primed = false;
    /* The screen belongs to whoever holds the radio. During a MiShare window the mode
     * manager paints it, and every counter here would describe a link that is not up. */
    if (!radioOn) {
        primed = false;
        return;
    }
    const uint32_t now = millis();
    if (now - lastPoll < 200) {
        return;
    }
    lastPoll = now;
    AdStatus status{};
    ad_stats_read(&status);
    if (!primed) {
        /* First poll is this build's "ready": show what the device is doing rather than
         * whatever setup() last painted. */
        primed = true;
        reportedUpload = status.upload_ok;
        reportedError = status.file_err;
        showScreen(Screen::Discovery, "Listening: AirDrop");
        return;
    }
    if (status.rx_active) {
        showAirDropProgress(status.rx_bytes, status.rx_total);
        outcomeAt = 0;
        return;
    }
    if (status.upload_ok != reportedUpload) {
        reportedUpload = status.upload_ok;
        showScreen(Screen::Complete, "Saved to microSD");
        outcomeAt = now;
        return;
    }
    if (status.file_err != reportedError) {
        reportedError = status.file_err;
        showScreen(Screen::Error,
                   status.file_errmsg[0] ? status.file_errmsg : "Transfer failed");
        outcomeAt = now;
        return;
    }
    /* An outcome is worth showing, not worth living on. Eight seconds of it, then back to
     * the state a person looking at the badge actually needs: "I am here, send me
     * something." */
    if (outcomeAt && now - outcomeAt > 8000) {
        outcomeAt = 0;
        showScreen(Screen::Discovery, "Listening: AirDrop");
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
    /* The diagnostics reader is created ONCE and outlives every radio cycle -- it reads
     * swappable status objects, not the link, so it is safe across the teardown the mode
     * manager performs. Pinned to core 0 with the other housekeeping and away from the
     * frame path on core 1. */
    if (xTaskCreatePinnedToCore(diagnosticsTask, "airdrop-diag", 8192, nullptr,
                                tskIDLE_PRIORITY + 1, nullptr, 0) == pdPASS) {
        return true;
    }
    log.println("AirDrop: cannot start diagnostics task");
    return false;
}

bool nativeAirDropRadioOn() { return radioOn; }

#endif
