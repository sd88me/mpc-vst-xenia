/* Xenia for MPC: gearmulator's Waldorf Microwave XT emulation (xtLib: the XT's 68k firmware plus its DSP56303 voice DSP) as an
 * mpc-vst-plugins engine (wrapper/engine.h). GPL-3.0.
 *
 * One emulator thread per instance runs the device through gearmulator's synthLib::Plugin (which resamples the XT's 40 kHz to
 * the host's 44.1 kHz), fills a ring of int16 stereo, and render() only drains it. Everything the host does reaches the device
 * as MIDI or sysex queued from the host's thread: notes and controllers as they are, parameters as XT single parameter change
 * sysex, sounds as a ROM single copied into the edit buffer. The sound parameter table is generated (tools/gen_params.py ->
 * xenia_params.h). Single mode, one part: the XT's Multi mode, Wave editor and Global settings are not exposed.
 *
 * ROM: <data_dir>/roms/ (scanned by xt::RomLoader: a 256 kB `.bin` full ROM, two 128 kB halves, or an OS update `.mid`).
 * None ships with the plugin. */
#include "fast_cores.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <exception>
#include <stdexcept>
#include <memory>
#include <mutex>
#include <string>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

extern "C" {
#include "engine.h"
}

#include "synthLib/deviceTypes.h"
#include "synthLib/midiTypes.h"
#include "synthLib/plugin.h"
#include "synthLib/romLoader.h"
#include "xtLib/xtDevice.h"
#include "xtLib/xtMidiTypes.h"
#include "xtLib/xtRomLoader.h"

#include "xenia_params.h"

namespace {

constexpr int kRate = 44100, kBlock = 128;
constexpr int kRingFrames = 16384;               // power of two
constexpr int kTargetFill = 1280;                // frames the emulator thread keeps queued (~29 ms)
constexpr int kBanks = 2, kPerBank = 100, kPatchSlots = 30, kDumpLen = 265;   // kBanks: the ROM's banks A and B (user banks follow)
constexpr int kBankTiles = 10, kMaxBanks = 64, kMaxPerBank = 256;
constexpr int kNameOff = 247, kNameLen = 16;     // in a single dump including its sysex header
constexpr int kParamOff = 7;                     // first parameter byte of a single dump
constexpr int kEditBuffer = 0x30;                // LocationH::SingleEditBufferMultiMode, location 0 = part 1: the XT boots in Multi mode, where a dump to 0x20 is ignored
constexpr int kDeviceId = 0x7f;                  // omni

using Dump = std::vector<uint8_t>;

std::mutex g_log_mutex;
FILE *g_log = nullptr;
unsigned g_log_users = 0;

struct LogSession {
    LogSession() {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        if (g_log_users++ == 0) {
            const char *path = getenv("XENIA_LOG");
            g_log = fopen(path ? path : "/tmp/xenia.log", "a");
        }
    }

    LogSession(const LogSession &) = delete;
    LogSession &operator=(const LogSession &) = delete;

    ~LogSession() {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        if (--g_log_users == 0 && g_log) {
            fclose(g_log);
            g_log = nullptr;
        }
    }
};

void xlog(const char *fmt, ...) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (!g_log) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
}

double thread_cpu_seconds(clockid_t clock) {
    timespec elapsed{};
    if (clock_gettime(clock, &elapsed) != 0) return -1.0;
    return elapsed.tv_sec + elapsed.tv_nsec * 1e-9;
}

enum CmdType : uint8_t { C_MIDI, C_PARAM, C_PRESET, C_PANIC, C_LOADDUMP, C_INIT };
struct HostTransport {
    double ppq = 0.0;
    double bpm = 0.0;
    uint32_t frame = 0;
    bool playing = false;
};

struct Cmd {
    CmdType type = C_MIDI;
    uint8_t m[3] = {0, 0, 0};
    int a = 0, b = 0;
    Dump dump;
};

uint8_t checksum(const Dump &d) {     // over the parameter bytes, stored before the closing F7
    uint8_t c = 0;
    for (size_t i = kParamOff; i + 2 < d.size(); i++) c += d[i];
    return c & 0x7f;
}

struct Inst {
    LogSession log;
    std::string dir;
    std::thread th;
    std::atomic<bool> stop{false}, ready{false}, failed{false}, names_done{false};

    /* audio ring: written by the emulator thread, drained by render() */
    std::vector<float> ring = std::vector<float>(kRingFrames * 2);     // float: a loud sound may pass full scale (no clipping here)
    std::atomic<uint32_t> wr{0}, rd{0};
    std::atomic<uint32_t> underruns{0}, blocks{0};
    std::atomic<int> dsp_cpu{0};

    // Offline reads publish an end frame. Only the offline caller can wait;
    // the live consumer continues to drain the ring without taking this lock.
    std::mutex offline_mutex;
    std::condition_variable offline_changed;
    std::atomic<bool> offline_requested{false};
    bool offline_active = false;
    uint32_t offline_target = 0;

    /* host -> emulator */
    std::mutex qm;
    std::vector<Cmd> q;
    HostTransport transport;
    std::atomic<unsigned> sound_gen{0};
    std::atomic<int> next_midi_bank{-1};                                   // bank select held until a valid program change

    /* what the UI reads: the edit buffer's raw parameter bytes, the current sound */
    std::atomic<uint8_t> raw[256];
    std::atomic<int> bank{0}, preset{0}, page{0};
    std::atomic<int> clock{100}, gain{250};
    std::atomic<int> play_sel[4];                             // which target each PLAY knob moves (index into g_play_keys)
    std::atomic<uint32_t> rev{1};
    std::mutex sm;                                            // names, status, the edit buffer dump
    char status[96] = "Starting...";
    char rom_name[96] = "";
    char names[kBanks][kPerBank][kNameLen + 1] = {};
    bool have[kBanks][kPerBank] = {};
    char cur_name[kNameLen + 1] = "";
    Dump cur;                                                 // the edit buffer as a dump (265 bytes) once a sound is loaded
    std::atomic<int> bpage{0};                                // the BANKS page's bank tile page
    struct UBank { std::string name; std::vector<Dump> sounds; std::vector<std::string> names; };
    std::vector<UBank> ubanks;                                // user banks (<data dir>/banks/), after ROM A and B; fixed after create()

    void bump() { rev.fetch_add(1, std::memory_order_relaxed); }
    void set_status(const char *s) {
        { std::lock_guard<std::mutex> l(sm); snprintf(status, sizeof status, "%s", s); }
        bump();
    }
    void push(Cmd &&c) { std::lock_guard<std::mutex> l(qm); if (q.size() < 4096) q.push_back(std::move(c)); }
};

std::unordered_map<std::string, int> &xt_index() {
    static std::unordered_map<std::string, int> m = [] {
        std::unordered_map<std::string, int> r;
        for (int i = 0; i < XT_NUM_PARAMS; i++) r[g_xt_params[i].key] = i;
        return r;
    }();
    return m;
}

int value_to_raw(const xt_param_t &p, int v) {
    int raw;
    switch (p.kind) {
    case 1: raw = p.lo + v; break;
    case 2: raw = 64 + 12 * v; break;
    case 3: raw = (p.map && v >= 0 && v < p.nmap) ? p.map[v] : p.lo; break;
    default: raw = v + p.off; break;
    }
    return std::min<int>(std::max<int>(raw, p.lo), p.hi);
}

int raw_to_value(const xt_param_t &p, int raw) {
    switch (p.kind) {
    case 1: return raw - p.lo;
    case 2: return (int)std::lround((raw - 64) / 12.0);
    case 3:
        for (int i = 0; i < p.nmap; i++) if (p.map[i] == raw) return i;
        return 0;
    default: return raw - p.off;
    }
}

synthLib::SMidiEvent sysex_event(std::initializer_list<uint8_t> bytes) {
    synthLib::SMidiEvent e(synthLib::MidiEventSource::Host);
    e.sysex.assign(bytes.begin(), bytes.end());
    return e;
}

synthLib::SMidiEvent dump_event(const Dump &d) {
    synthLib::SMidiEvent e(synthLib::MidiEventSource::Host);
    e.sysex.assign(d.begin(), d.end());
    return e;
}

/* A request for ROM single (bank, program) or for the edit buffer */
synthLib::SMidiEvent request_single(int buf, int loc) {
    return sysex_event({0xf0, 0x3e, 0x0e, kDeviceId, (uint8_t)xt::SysexCommand::SingleRequest, (uint8_t)buf, (uint8_t)loc, 0xf7});
}

synthLib::SMidiEvent param_change(int idx, int raw) {
    return sysex_event({0xf0, 0x3e, 0x0e, kDeviceId, (uint8_t)xt::SysexCommand::SingleParameterChange, 0x00,
                        (uint8_t)((idx >> 7) & 0x7f), (uint8_t)(idx & 0x7f), (uint8_t)(raw & 0x7f), 0xf7});
}

void tune_thread() {
    int nice_val = 5;                      // the emulator thread yields to MPC's own audio and UI threads
    if (const char *e = getenv("XENIA_NICE")) nice_val = atoi(e);
    if (nice_val) setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), nice_val);
}

/* The sound the host last asked for; the dump arrives from the device (or its cache) some blocks later */
struct Want { bool active = false; int bank = 0, prog = 0; int waited = 0; };

void apply_loaded(Inst *in, const Dump &d) {
    Dump e = d;
    e[5] = kEditBuffer;
    e[6] = 0;
    e[e.size() - 2] = checksum(e);
    {
        std::lock_guard<std::mutex> l(in->sm);
        in->cur = e;
        char nm[kNameLen + 1];
        for (int i = 0; i < kNameLen; i++) nm[i] = (char)(e[kNameOff + i] >= 32 && e[kNameOff + i] < 127 ? e[kNameOff + i] : ' ');
        nm[kNameLen] = 0;
        for (int i = kNameLen - 1; i >= 0 && nm[i] == ' '; i--) nm[i] = 0;
        snprintf(in->cur_name, sizeof in->cur_name, "%s", nm);
    }
    for (int i = 0; i < XT_NUM_PARAMS; i++) in->raw[g_xt_params[i].idx].store(e[kParamOff + g_xt_params[i].idx]);
    // The host-side selection may have advanced while this dump was in flight.
    in->bump();
}

// ---- user banks: every .syx / .mid under <data dir>/banks/ holding XT single dumps is a bank (named after its file or folder)
// A single dump: F0 3E 0E <dev> 10 <bank> <prog> <256 bytes> <checksum> F7 (265). In a Standard MIDI File the F0 is followed by a
// length, so dumps are found by their "3E 0E <dev> 10" header and a valid checksum, F0 put back. The all-singles bundle
// (F0 3E 0E <dev> 10 10 00 <256 x 256 bytes> <cs> F7) splits into 256 sounds.
Dump edit_dump(const uint8_t *data256) {
    Dump d = {0xf0, 0x3e, 0x0e, (uint8_t)kDeviceId, 0x10, (uint8_t)kEditBuffer, 0x00};
    d.insert(d.end(), data256, data256 + 256);
    d.push_back(0);
    d.push_back(0xf7);
    d[d.size() - 2] = checksum(d);
    return d;
}

std::string dump_name(const Dump &d) {
    std::string s;
    for (int i = 0; i < kNameLen; i++) { const uint8_t c = d[kNameOff + i]; s += (char)(c >= 32 && c < 127 ? c : ' '); }
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

std::vector<Dump> parse_sounds(const std::vector<uint8_t> &f) {
    std::vector<Dump> out;
    const size_t n = f.size();
    for (size_t p = 0; p + 4 < n && out.size() < (size_t)kMaxPerBank; p++) {
        if (f[p] != 0x3e || f[p + 1] != 0x0e || f[p + 3] != 0x10) continue;
        if (f[p + 4] == 0x10 && p + 65543 < n && f[p + 65543] == 0xf7) {           // all singles: 256 x 256 data bytes
            for (int i = 0; i < 256 && out.size() < (size_t)kMaxPerBank; i++) out.push_back(edit_dump(&f[p + 6 + i * 256]));
            p += 65543;
            continue;
        }
        if (p + 263 < n && f[p + 263] == 0xf7) {
            Dump d(f.begin() + p, f.begin() + p + 264);
            d.insert(d.begin(), 0xf0);
            if (checksum(d) != d[d.size() - 2]) continue;                          // not a dump: bytes that look like a header
            out.push_back(edit_dump(&d[7]));
            p += 263;
        }
    }
    return out;
}

void scan_dir(const std::string &dir, const std::string &rel, std::vector<std::pair<std::string, std::string>> &files, int depth) {
    DIR *d = opendir(dir.c_str());
    if (!d || depth > 4) { if (d) closedir(d); return; }
    while (struct dirent *e = readdir(d)) {
        const std::string nm = e->d_name;
        if (nm.empty() || nm[0] == '.' || nm.find(':') != std::string::npos) continue;
        const std::string full = dir + "/" + nm, r = rel.empty() ? nm : rel + "/" + nm;
        struct stat st;
        if (stat(full.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) { scan_dir(full, r, files, depth + 1); continue; }
        std::string low = nm;
        for (char &c : low) c = (char)tolower((unsigned char)c);
        if (low.size() > 4 && (low.compare(low.size() - 4, 4, ".syx") == 0 || low.compare(low.size() - 4, 4, ".mid") == 0) && st.st_size < (8 << 20))
            files.push_back({r, full});
    }
    closedir(d);
}

void load_user_banks(Inst *in) {
    std::vector<std::pair<std::string, std::string>> files;
    scan_dir(in->dir + "/banks", "", files, 0);
    std::sort(files.begin(), files.end());
    std::unordered_map<std::string, int> per_folder;
    for (auto &f : files) { const size_t s = f.first.rfind('/'); per_folder[s == std::string::npos ? "" : f.first.substr(0, s)]++; }
    for (auto &f : files) {
        if ((int)in->ubanks.size() + kBanks >= kMaxBanks) break;
        FILE *fp = fopen(f.second.c_str(), "rb");
        if (!fp) continue;
        std::vector<uint8_t> data;
        uint8_t buf[65536];
        size_t r;
        while ((r = fread(buf, 1, sizeof buf, fp)) > 0) data.insert(data.end(), buf, buf + r);
        fclose(fp);
        Inst::UBank b;
        b.sounds = parse_sounds(data);
        if (b.sounds.empty()) continue;
        // the name: the folder when it holds only this file ("factory_1997"), else the file name without its extension
        const size_t s = f.first.rfind('/');
        const std::string folder = s == std::string::npos ? "" : f.first.substr(0, s), file = s == std::string::npos ? f.first : f.first.substr(s + 1);
        const std::string top = folder.substr(0, folder.find('/'));
        b.name = (!folder.empty() && per_folder[folder] == 1) ? folder : (top.empty() ? file.substr(0, file.rfind('.')) : top + " " + file.substr(0, file.rfind('.')));
        for (char &c : b.name) if (c == '/' || c == '_') c = ' ';
        for (auto &d : b.sounds) b.names.push_back(dump_name(d));
        xlog("[banks] %s: %zu sounds (%s)", b.name.c_str(), b.sounds.size(), f.first.c_str());
        in->ubanks.push_back(std::move(b));
    }
}

int nbanks(const Inst *in) { return kBanks + (int)in->ubanks.size(); }
int bank_count(const Inst *in, int b) { return b < kBanks ? kPerBank : b < nbanks(in) ? (int)in->ubanks[b - kBanks].sounds.size() : 0; }
std::string bank_label(const Inst *in, int b) { return b < kBanks ? std::string("BANK ") + (char)('A' + b) : b < nbanks(in) ? in->ubanks[b - kBanks].name : ""; }
bool sound_known(Inst *in, int b, int q) { return b >= 0 && q >= 0 && q < bank_count(in, b) && (b >= kBanks || in->have[b][q]); }   // sm held for ROM banks
std::string sound_name(Inst *in, int b, int q) { return b < kBanks ? std::string(in->names[b][q]) : q < bank_count(in, b) ? in->ubanks[b - kBanks].names[q] : ""; }

// "XNN1 <rom hash>\n" then one "<bank> <prog> <name>" line per sound
bool load_names(Inst *in, const std::string &path, const char *key) {
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return false;
    char line[128];
    bool ok = fgets(line, sizeof line, f) && !strncmp(line, "XNN1 ", 5) && !strncmp(line + 5, key, strlen(key));
    int count = 0;
    std::lock_guard<std::mutex> l(in->sm);
    while (ok && fgets(line, sizeof line, f)) {
        int b, q, off = 0;
        if (sscanf(line, "%d %d %n", &b, &q, &off) < 2 || b < 0 || b >= kBanks || q < 0 || q >= kPerBank) continue;
        line[strcspn(line, "\r\n")] = 0;
        snprintf(in->names[b][q], sizeof in->names[b][q], "%.*s", kNameLen, line + off);
        in->have[b][q] = true;
        count++;
    }
    fclose(f);
    if (count != kBanks * kPerBank) {   // incomplete or for another ROM: scan
        for (auto &bk : in->have) for (bool &h : bk) h = false;
        return false;
    }
    return true;
}

void save_names(Inst *in, const std::string &path, const char *key) {
    const std::string tmp = path + ".tmp";
    FILE *f = fopen(tmp.c_str(), "w");
    if (!f) return;
    fprintf(f, "XNN1 %s\n", key);
    {
        std::lock_guard<std::mutex> l(in->sm);
        for (int b = 0; b < kBanks; b++) for (int q = 0; q < kPerBank; q++) fprintf(f, "%d %d %s\n", b, q, in->names[b][q]);
    }
    if (fclose(f) == 0) rename(tmp.c_str(), path.c_str());
}

void emu_main(Inst *in) {
    tune_thread();
    in->set_status("Looking for the XT ROM...");
    std::string roms = in->dir + "/roms";
    synthLib::RomLoader::addSearchPath(roms);
    xt::Rom rom = xt::RomLoader::findROM();
    if (!rom.isValid()) {
        in->set_status("No Microwave XT ROM in xenia/roms/");
        in->failed = true;
        in->bump();
        return;
    }
    { std::lock_guard<std::mutex> l(in->sm); snprintf(in->rom_name, sizeof in->rom_name, "%s", rom.getFilename().c_str()); }
    in->set_status("Booting the XT (this takes a while)...");
    xlog("[emu] ROM %s", rom.getFilename().c_str());
    char rom_key[32];
    {
        uint64_t h = 1469598103934665603ull;
        for (uint8_t b : rom.getData()) h = (h ^ b) * 1099511628211ull;
        snprintf(rom_key, sizeof rom_key, "%016llx", (unsigned long long)h);
    }
    const std::string names_cache = in->dir + "/rom-names.cache";
    const bool names_cached = load_names(in, names_cache, rom_key);
    if (names_cached) xlog("[names] from %s", names_cache.c_str());

    fastcores::Placement placement;
    std::unique_ptr<xt::Device> dev;
    std::unique_ptr<synthLib::Plugin> plugin;
    try {
        synthLib::DeviceCreateParams p;
        p.romData = rom.getData();
        p.romName = rom.getFilename();
        p.hostSamplerate = (float)kRate;
        dev.reset(new xt::Device(p));
        if (!dev->isValid()) throw std::runtime_error("the XT firmware did not start");
        dev->setDspClockPercent((uint32_t)in->clock.load());
        plugin.reset(new synthLib::Plugin(dev.get(), [](synthLib::Device *d) { return d; }));
        plugin->setHostSamplerate((float)kRate, 0.0f);
        plugin->setBlockSize(kBlock);
    } catch (const std::exception &e) {
        char b[96];
        snprintf(b, sizeof b, "XT start failed: %.70s", e.what());
        in->set_status(b);
        in->failed = true;
        xlog("[emu] %s", b);
        return;
    }
    xlog("[emu] booted");
    const auto workers = dev->getWorkerThreads();
    if (workers.dsp != pthread_t{}) placement.assign(workers.dsp, workers.microcontroller);
    clockid_t dsp_clock{};
    const bool has_dsp_clock = workers.dsp != pthread_t{} && pthread_getcpuclockid(workers.dsp, &dsp_clock) == 0;

    float outl[kBlock], outr[kBlock];
    synthLib::TAudioInputs inputs = {};
    synthLib::TAudioOutputs outputs = {};
    outputs[0] = outl;
    outputs[1] = outr;
    std::vector<synthLib::SMidiEvent> midiOut;

    Want want;
    bool dirty[256] = {};
    uint8_t pending[256] = {};
    int next_req = 0, applied_clock = in->clock.load();
    const int first_bank = in->bank.load() < kBanks ? in->bank.load() : 0;
    bool harvest_done = names_cached;
    if (names_cached) in->names_done = true;
    int harvest_passes = 0;
    double last_dsp_seconds = has_dsp_clock ? thread_cpu_seconds(dsp_clock) : -1.0;
    auto last_t = std::chrono::steady_clock::now();
    uint32_t block_no = 0;
    // The name scan keeps the XT sending dumps for ~4 s; notes that reach it meanwhile can be lost (silence) or their note off can
    // (a hung note). So the names are cached per ROM (<data dir>/rom-names.cache, keyed by a hash of the ROM) and the scan runs
    // only once per ROM, pausing for ~2 s after any note.
    int64_t last_note_block = -100000;
    // A project's sound given before the boot waits for the firmware's first answer (sent at once, the not-yet-running XT dropped it
    // and the edit buffer stayed in its power-on state: silence).
    Dump deferred;

    auto ask_for_sound = [&](int bank, int prog) {
        want.active = true; want.bank = bank; want.prog = prog; want.waited = 0;
        xlog("[sound] request single %d/%d", bank, prog);
        plugin->addMidiEvent(request_single(bank, prog));
    };

    auto produce = [&](int frames) {
        std::vector<Cmd> cmds;
        HostTransport transport;
        {
            std::lock_guard<std::mutex> l(in->qm);
            cmds.swap(in->q);
            transport = in->transport;
        }
        for (auto &c : cmds) {
            switch (c.type) {
            case C_MIDI: {
                if (transport.playing && c.m[0] >= 0xf0) break;
                synthLib::SMidiEvent e(synthLib::MidiEventSource::Host, c.m[0], c.m[1], c.m[2]);
                plugin->addMidiEvent(e);
                if ((c.m[0] & 0xe0) == 0x80) last_note_block = block_no;   // note on / off: the name scan pauses
                break;
            }
            case C_PARAM:
                pending[c.a & 255] = (uint8_t)c.b;
                dirty[c.a & 255] = true;
                break;
            case C_PRESET:
                memset(dirty, 0, sizeof dirty);
                ask_for_sound(c.a, c.b);
                break;
            case C_PANIC:
                for (uint8_t ch = 0; ch < 16; ch++) {
                    plugin->addMidiEvent(synthLib::SMidiEvent(synthLib::MidiEventSource::Host, (uint8_t)(0xb0 | ch), 123, 0));
                    plugin->addMidiEvent(synthLib::SMidiEvent(synthLib::MidiEventSource::Host, (uint8_t)(0xb0 | ch), 120, 0));
                }
                break;
            case C_LOADDUMP:
                memset(dirty, 0, sizeof dirty);
                apply_loaded(in, c.dump);
                if (!in->ready.load()) { deferred = c.dump; break; }   // the firmware may not be up yet: sent when it first answers
                want.active = false;
                plugin->addMidiEvent(dump_event(c.dump));
                break;
            case C_INIT:
                for (int i = 0; i < XT_NUM_PARAMS; i++) {
                    pending[g_xt_params[i].idx] = (uint8_t)g_xt_params[i].def;
                    dirty[g_xt_params[i].idx] = true;
                    in->raw[g_xt_params[i].idx].store((uint8_t)g_xt_params[i].def);     // the value cache the UI and the state read
                }
                in->bump();
                break;
            }
        }
        // parameter writes, coalesced: the XT's MIDI input is a 31250 baud UART, so a sweep must not queue hundreds of messages
        int sent = 0;
        for (int i = 0; i < 256 && sent < 6; i++) {
            if (!dirty[i]) continue;
            dirty[i] = false;
            plugin->addMidiEvent(param_change(i, pending[i]));
            sent++;
        }
        // names of the ROM sounds, a few requests per block until every one is known (current bank first)
        if (!harvest_done && !want.active && !in->offline_requested &&
            (int64_t)block_no - last_note_block > 690 && (block_no & 3) == 0) {
            while (next_req < kBanks * kPerBank) {
                const int bank = (first_bank + next_req / kPerBank) % kBanks, prog = next_req % kPerBank;
                next_req++;
                std::lock_guard<std::mutex> l(in->sm);
                if (in->have[bank][prog]) continue;
                plugin->addMidiEvent(request_single(bank, prog));
                break;
            }
            if (next_req >= kBanks * kPerBank) {
                // a dump the XT dropped leaves its name unknown: scan again for what is still missing (bounded)
                bool missing = false;
                { std::lock_guard<std::mutex> l(in->sm); for (int b = 0; b < kBanks && !missing; b++) for (int q = 0; q < kPerBank; q++) if (!in->have[b][q]) { missing = true; break; } }
                if (missing && ++harvest_passes < 20) { next_req = 0; xlog("[names] pass %d: some names still missing", harvest_passes); }
                else {
                    harvest_done = true;
                    in->names_done = true;
                    if (!missing) save_names(in, names_cache, rom_key);
                    xlog("[names] done at block %u%s", block_no, missing ? " (some missing, not cached)" : "");
                }
            }
        }
        if (want.active && ++want.waited % 200 == 0) { xlog("[sound] still waiting for %d/%d", want.bank, want.prog); plugin->addMidiEvent(request_single(want.bank, want.prog)); }

        // The PPQ value refers to the first frame requested by the host, behind
        // the block being produced here when there is audio queued in the ring.
        const uint32_t ahead = in->wr.load(std::memory_order_relaxed) - transport.frame;
        const double ppq = transport.ppq + ahead * transport.bpm / (60.0 * kRate);
        plugin->process(inputs, outputs, frames, static_cast<float>(transport.bpm),
                        ppq, transport.playing, transport.bpm > 0.0);
        block_no++;

        midiOut.clear();
        plugin->getMidiOut(midiOut);
        for (auto &e : midiOut) {
            const auto &sx = e.sysex;
            if (sx.size() != (size_t)kDumpLen || sx[0] != 0xf0 || sx[1] != 0x3e || sx[2] != 0x0e || sx[4] != (uint8_t)xt::SysexCommand::SingleDump) continue;
            const int bank = sx[5], prog = sx[6];
            if (bank < kBanks && prog < kPerBank) {
                std::lock_guard<std::mutex> l(in->sm);
                for (int i = 0; i < kNameLen; i++) {
                    const uint8_t ch = sx[kNameOff + i];
                    in->names[bank][prog][i] = (char)(ch >= 32 && ch < 127 ? ch : ' ');
                }
                in->names[bank][prog][kNameLen] = 0;
                for (int i = kNameLen - 1; i >= 0 && in->names[bank][prog][i] == ' '; i--) in->names[bank][prog][i] = 0;
                in->have[bank][prog] = true;
                if ((block_no & 7) == 0 || want.active) in->bump();
            }
            if (want.active && bank == want.bank && prog == want.prog) {
                want.active = false;
                xlog("[sound] loaded %d/%d \"%s\"", bank, prog, in->names[bank][prog]);
                if (!deferred.empty()) {                     // a project's sound given before the boot: it wins over the ROM's
                    plugin->addMidiEvent(dump_event(deferred));
                    apply_loaded(in, deferred);
                    deferred.clear();
                } else {
                    Dump d(sx.begin(), sx.end());
                    d[5] = kEditBuffer;
                    d[6] = 0;
                    d[d.size() - 2] = checksum(d);
                    plugin->addMidiEvent(dump_event(d));
                    apply_loaded(in, d);
                }
            }
        }

        const float g = in->gain.load() / 100.0f;      // full scale = 1.0; above it passes on, only a runaway value is held at +-8
        uint32_t w = in->wr.load(std::memory_order_relaxed);
        for (int i = 0; i < frames; i++) {
            in->ring[(w & (kRingFrames - 1)) * 2] = std::max(-8.0f, std::min(8.0f, outl[i] * g));
            in->ring[(w & (kRingFrames - 1)) * 2 + 1] = std::max(-8.0f, std::min(8.0f, outr[i] * g));
            w++;
        }
        in->wr.store(w, std::memory_order_release);
    };

    // first sound, and a short run so the ring starts full
    // (a user bank's sound comes from a project's state as a held dump: the first request only waits for the firmware)
    ask_for_sound(in->bank.load() < kBanks ? in->bank.load() : 0, in->bank.load() < kBanks ? in->preset.load() : 0);
    in->set_status("Warming up...");
    // (the first sound's edit buffer must have arrived, or the first notes play the ROM's power-on state: silence)
    constexpr uint32_t startupFill = kTargetFill + 2 * kBlock;
    for (unsigned i = 0; (i < startupFill / kBlock || (want.active && i < 4000)) && !in->stop; ++i) {
        produce(kBlock);
        const uint32_t written = in->wr.load(std::memory_order_relaxed);
        if (written > startupFill)
            in->rd.store(written - startupFill, std::memory_order_relaxed);
    }
    placement.finishStartup(workers.microcontroller);
    in->ready = true;
    in->set_status("Ready - ROM loaded");
    xlog("[emu] ready");

    while (!in->stop) {
        const uint32_t consumed = in->rd.load(std::memory_order_acquire);
        const uint32_t fill = in->wr.load(std::memory_order_relaxed) - consumed;
        int frames = kBlock;
        const bool offline = in->offline_requested.load(std::memory_order_acquire);
        if (offline) {
            std::unique_lock<std::mutex> lock(in->offline_mutex);
            if (!in->offline_requested || in->stop) continue;
            const uint32_t produced = in->wr.load(std::memory_order_relaxed);
            if (!in->offline_active) {
                // Discard the live lookahead. New audio begins at the next demand.
                in->rd.store(produced, std::memory_order_release);
                in->offline_target = produced;
                in->offline_active = true;
                in->offline_changed.notify_all();
            }
            in->offline_changed.wait(lock, [&] {
                return in->stop || !in->offline_active || in->offline_target != produced;
            });
            if (in->stop || !in->offline_active) continue;
            frames = static_cast<int>(std::min<uint32_t>(in->offline_target - produced, kBlock));
        } else if (fill >= (uint32_t)kTargetFill || fill + kBlock > (uint32_t)kRingFrames) {
            std::this_thread::sleep_for(std::chrono::microseconds(500));
            continue;
        }
        const int want_clock = in->clock.load();
        if (want_clock != applied_clock) {
            dev->setDspClockPercent((uint32_t)want_clock);
            applied_clock = want_clock;
        }
        produce(frames);
        if (offline) {
            std::lock_guard<std::mutex> lock(in->offline_mutex);
            in->offline_changed.notify_all();
        }
        in->blocks.fetch_add(1, std::memory_order_relaxed);

        if (has_dsp_clock && (block_no % 690) == 0) {         // ~2 s in steady playback
            const auto now = std::chrono::steady_clock::now();
            const double dsp_seconds = thread_cpu_seconds(dsp_clock);
            const double dt = std::chrono::duration<double>(now - last_t).count();
            if (last_dsp_seconds >= 0.0 && dsp_seconds >= last_dsp_seconds && dt > 0.1)
                in->dsp_cpu = static_cast<int>((dsp_seconds - last_dsp_seconds) / dt * 100.0);
            last_dsp_seconds = dsp_seconds;
            last_t = now;
        }
    }
    xlog("[emu] stopping");
    plugin.reset();
    dev.reset();
}

/* ------------------------------------------------------------------ the engine interface */

void *eng_create(const char *dir) {
    auto in = std::make_unique<Inst>();
    in->dir = dir ? dir : "";
    for (auto &r : in->raw) r.store(0);
    for (int i = 0; i < 4; i++) in->play_sel[i] = g_play_default[i];
    for (int i = 0; i < XT_NUM_PARAMS; i++) in->raw[g_xt_params[i].idx].store((uint8_t)g_xt_params[i].def);
    load_user_banks(in.get());
    in->th = std::thread(emu_main, in.get());
    return in.release();
}

void eng_destroy(void *p) {
    Inst *in = (Inst *)p;
    if (!in) return;
    {
        std::lock_guard<std::mutex> lock(in->offline_mutex);
        in->stop = true;
        in->offline_changed.notify_all();
    }
    if (in->th.joinable()) in->th.join();
    delete in;
}

void select_sound(Inst *in, int bank, int prog, bool follow_bank_page = false);

void eng_midi(void *p, const uint8_t *msg, int len) {
    Inst *in = (Inst *)p;
    if (!in || !msg || len < 1 || len > 3 || msg[0] < 0x80) return;
    if (msg[0] >= 0xf0) {
        using namespace synthLib;
        const bool songPosition = msg[0] == M_SONGPOSITION && len == 3;
        const bool realtime = len == 1 && (msg[0] == M_TIMINGCLOCK || msg[0] == M_START ||
                                          msg[0] == M_CONTINUE || msg[0] == M_STOP);
        if (!songPosition && !realtime) return;
    }
    const uint8_t st = msg[0] & 0xf0;
    if (st == 0xc0 && len >= 2) {
        const int pending = in->next_midi_bank.load();
        const int bank = pending >= 0 ? pending : in->bank.load();
        if (msg[1] < bank_count(in, bank)) {
            if (pending >= 0) {
                int expected = pending;
                in->next_midi_bank.compare_exchange_strong(expected, -1);
            }
            select_sound(in, bank, msg[1], true);
        }
        return;
    }
    if (st == 0xb0 && len >= 3 && msg[1] == 0) {          // bank select MSB: ROM and user banks
        if (msg[2] < nbanks(in)) in->next_midi_bank = msg[2];
        return;
    }
    if (st == 0xb0 && len >= 3 && msg[1] == 32) return;
    Cmd c;
    c.type = C_MIDI;
    c.m[0] = msg[0];
    c.m[1] = len > 1 ? msg[1] : 0;
    c.m[2] = len > 2 ? msg[2] : 0;
    in->push(std::move(c));
}

int slot_key(const char *key, const char *prefix, int max, bool *on) {
    const size_t n = strlen(prefix);
    if (strncmp(key, prefix, n) != 0) return 0;
    char *end = nullptr;
    const long v = strtol(key + n, &end, 10);
    if (end == key + n || v < 1 || v > max) return 0;
    if (*end == 0) { *on = false; return (int)v; }
    if (strcmp(end, "_on") == 0) { *on = true; return (int)v; }
    return 0;
}

int pages(int count) { return std::max(1, (count + kPatchSlots - 1) / kPatchSlots); }

void select_sound(Inst *in, int bank, int prog, bool follow_bank_page) {
    ++in->sound_gen;
    bank = std::max(0, std::min(nbanks(in) - 1, bank));
    prog = std::max(0, std::min(bank_count(in, bank) - 1, prog));
    in->bank = bank;
    in->preset = prog;
    in->page = prog / kPatchSlots;
    if (follow_bank_page) in->bpage = bank / kBankTiles;
    Cmd c;
    if (bank < kBanks) {                    // a ROM sound: the XT sends it, the emulator thread puts it in the edit buffer
        c.type = C_PRESET;
        c.a = bank;
        c.b = prog;
    } else {                                // a user bank's sound: its dump goes to the edit buffer as it is
        c.type = C_LOADDUMP;
        c.dump = in->ubanks[bank - kBanks].sounds[prog];
    }
    in->push(std::move(c));
    in->bump();
}

int hexval(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

void restore_state(Inst *in, const char *s) {
    ++in->sound_gen;
    in->next_midi_bank = -1;
    auto num = [&](const char *k, int def) {
        const char *q = strstr(s, k);
        return q ? atoi(q + strlen(k)) : def;
    };
    in->bank = std::max(0, std::min(nbanks(in) - 1, num("\"bank\":", 0)));
    in->preset = std::max(0, std::min(bank_count(in, in->bank) - 1, num("\"preset\":", 0)));
    in->page = in->preset / kPatchSlots;
    in->bpage = in->bank / kBankTiles;
    in->gain = std::max(10, std::min(400, num("\"gain\":", 250)));
    in->clock = std::max(10, std::min(100, num("\"clock\":", 100)));
    for (int i = 0; i < 4; i++) {
        char k[8];
        snprintf(k, sizeof k, "\"p%d\":", i + 1);
        in->play_sel[i] = std::max(0, std::min(PLAY_NUM - 1, num(k, g_play_default[i])));
    }
    const char *h = strstr(s, "\"single\":\"");
    if (h) {
        h += 10;
        Dump d;
        while (hexval(h[0]) >= 0 && hexval(h[1]) >= 0) { d.push_back((uint8_t)(hexval(h[0]) * 16 + hexval(h[1]))); h += 2; }
        if (d.size() == (size_t)kDumpLen && d.front() == 0xf0 && d.back() == 0xf7) {
            Cmd c;
            c.type = C_LOADDUMP;
            c.dump = std::move(d);
            in->push(std::move(c));
            return;
        }
    }
    select_sound(in, in->bank, in->preset);
}

void eng_set(void *p, const char *key, const char *val) {
    Inst *in = (Inst *)p;
    if (!in || !key || !val) return;
    bool on = false;
    int n;
    // bank tiles: tile n of the bank page (ROM A, ROM B, then the user banks); a new bank starts on its first sound
    if ((n = slot_key(key, "bank_slot_", kBankTiles, &on)) && !on) {
        const int b = in->bpage * kBankTiles + n - 1;
        if (atoi(val) && b < nbanks(in)) select_sound(in, b, b == in->bank ? in->preset.load() : 0);
        return;
    }
    if ((n = slot_key(key, "patch_slot_", kPatchSlots, &on)) && !on) {
        if (atoi(val) && in->page * kPatchSlots + n - 1 < bank_count(in, in->bank)) select_sound(in, in->bank, in->page * kPatchSlots + n - 1);
        return;
    }
    if (!strcmp(key, "patch_page_prev")) { if (atoi(val) && in->page > 0) { in->page--; in->bump(); } return; }
    if (!strcmp(key, "patch_page_next")) { if (atoi(val) && in->page + 1 < pages(bank_count(in, in->bank))) { in->page++; in->bump(); } return; }
    if (!strcmp(key, "bank_page_prev")) { if (atoi(val) && in->bpage > 0) { in->bpage--; in->bump(); } return; }
    if (!strcmp(key, "bank_page_next")) { if (atoi(val) && (in->bpage + 1) * kBankTiles < nbanks(in)) { in->bpage++; in->bump(); } return; }
    if (!strcmp(key, "preset")) { select_sound(in, in->bank, atoi(val)); return; }
    if (!strcmp(key, "bank_index")) {
        const int b = std::max(0, std::min(nbanks(in) - 1, atoi(val)));
        if (b != in->bank) select_sound(in, b, in->preset.load(), true);
        return;
    }
    // the stepper arrows send these verbs (momentary, 1 on press); step with wrap-around
    if (!strcmp(key, "preset_next") || !strcmp(key, "preset_prev")) {
        if (atoi(val)) {
            const int cnt = bank_count(in, in->bank), d = !strcmp(key, "preset_next") ? 1 : cnt - 1;
            select_sound(in, in->bank, (in->preset + d) % cnt);
        }
        return;
    }
    if (!strcmp(key, "bank_next") || !strcmp(key, "bank_prev")) {
        if (atoi(val)) {
            const int nb = nbanks(in), b = (in->bank + (!strcmp(key, "bank_next") ? 1 : nb - 1)) % nb;
            select_sound(in, b, in->preset.load(), true);
        }
        return;
    }
    if (!strcmp(key, "random_sound")) {               // a random sound from every bank that has one (never the current one)
        if (atoi(val)) {
            std::vector<int> pick;
            {
                std::lock_guard<std::mutex> l(in->sm);
                for (int b = 0; b < nbanks(in); b++)
                    for (int q = 0; q < bank_count(in, b); q++)
                        if (sound_known(in, b, q) && !(b == in->bank && q == in->preset)) pick.push_back(b * kMaxPerBank + q);
            }
            if (!pick.empty()) {
                static std::atomic<uint32_t> seed{(uint32_t)std::chrono::steady_clock::now().time_since_epoch().count() | 1u};
                uint32_t x = seed.load();
                x ^= x << 13; x ^= x >> 17; x ^= x << 5;
                seed.store(x);
                const int r = pick[x % pick.size()];
                select_sound(in, r / kMaxPerBank, r % kMaxPerBank, true);
            }
        }
        return;
    }
    if (!strcmp(key, "all_notes_off")) { if (atoi(val)) { Cmd c; c.type = C_PANIC; in->push(std::move(c)); } return; }
    if (!strcmp(key, "reload_patch")) { if (atoi(val)) select_sound(in, in->bank, in->preset); return; }
    if (!strcmp(key, "init_patch")) { if (atoi(val)) { ++in->sound_gen; Cmd c; c.type = C_INIT; in->push(std::move(c)); } return; }
    if (!strcmp(key, "dsp_clock")) { in->clock = std::max(10, std::min(100, atoi(val))); return; }
    if (!strcmp(key, "gain")) { in->gain = std::max(10, std::min(400, atoi(val))); return; }
    if (!strcmp(key, "state")) { restore_state(in, val); return; }
    if (!strncmp(key, "play", 4) && (key[4] >= '1' && key[4] <= '4') && !key[5]) {        // the target popup of PLAY knob n
        for (int i = 0; i < PLAY_NUM; i++) if (!strcmp(val, g_play_labels[i])) { in->play_sel[key[4] - '1'] = i; in->bump(); break; }
        return;
    }
    if (!strncmp(key, "play_v", 6) && key[6] >= '1' && key[6] <= '4' && !key[7]) {         // PLAY knob n: write the raw byte of its target
        auto pt = xt_index().find(g_play_keys[in->play_sel[key[6] - '1'].load()]);
        if (pt == xt_index().end()) return;
        const int idx = g_xt_params[pt->second].idx, raw = std::max(0, std::min(127, atoi(val)));
        in->raw[idx].store((uint8_t)raw);
        Cmd c;
        c.type = C_PARAM;
        c.a = idx;
        c.b = raw;
        in->push(std::move(c));
        return;
    }
    auto it = xt_index().find(key);
    if (it == xt_index().end()) return;
    const xt_param_t &q = g_xt_params[it->second];
    const int raw = value_to_raw(q, atoi(val));
    in->raw[q.idx].store((uint8_t)raw);
    Cmd c;                                              // the emulator thread coalesces: a = index, b = raw
    c.type = C_PARAM;
    c.a = q.idx;
    c.b = raw;
    in->push(std::move(c));
}

int put(char *buf, int n, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int r = vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return r < 0 ? 0 : std::min(r, n - 1);
}

int eng_get(void *p, const char *key, char *buf, int n) {
    Inst *in = (Inst *)p;
    if (!in || !key || n < 2) return -1;
    bool on = false;
    int k;
    if ((k = slot_key(key, "bank_slot_", kBankTiles, &on))) {
        const int b = in->bpage * kBankTiles + k - 1;
        if (on) return put(buf, n, "%d", b == in->bank ? 1 : 0);
        return put(buf, n, "%s", bank_label(in, b).c_str());
    }
    if ((k = slot_key(key, "patch_slot_", kPatchSlots, &on))) {
        const int idx = in->page * kPatchSlots + k - 1, b = in->bank;
        if (on) return put(buf, n, "%d", idx == in->preset ? 1 : 0);
        if (idx >= bank_count(in, b)) return put(buf, n, "%s", "");
        std::lock_guard<std::mutex> l(in->sm);
        return put(buf, n, "%03d %s", idx + 1, sound_known(in, b, idx) ? sound_name(in, b, idx).c_str() : "");
    }
    if (!strcmp(key, "patch_page_text")) return put(buf, n, "PAGE %d / %d", in->page + 1, pages(bank_count(in, in->bank)));
    if (!strcmp(key, "bank_page_text")) return put(buf, n, "BANKS %d / %d", in->bpage + 1, (nbanks(in) + kBankTiles - 1) / kBankTiles);
    if (!strcmp(key, "bank_count")) return put(buf, n, "%d", nbanks(in));
    if (!strcmp(key, "preset")) return put(buf, n, "%d", in->preset.load());
    if (!strcmp(key, "bank_index")) return put(buf, n, "%d", in->bank.load());
    if (!strcmp(key, "bank_name")) return put(buf, n, "%s", bank_label(in, in->bank).c_str());
    if (!strcmp(key, "preset_name")) {
        std::lock_guard<std::mutex> l(in->sm);
        const int b = in->bank, pr = in->preset;
        // the loaded sound's own name once it is in the edit buffer, the ROM table's before that
        const std::string nm = in->cur_name[0] ? std::string(in->cur_name) : (sound_known(in, b, pr) ? sound_name(in, b, pr) : std::string());
        return put(buf, n, "%03d %s", pr + 1, nm.c_str());
    }
    if (!strcmp(key, "rom_name")) { std::lock_guard<std::mutex> l(in->sm); return put(buf, n, "%s", in->rom_name[0] ? in->rom_name : "-"); }
    if (!strcmp(key, "loading_status")) { std::lock_guard<std::mutex> l(in->sm); return put(buf, n, "%s", in->status); }
    if (!strcmp(key, "engine_stats")) return put(buf, n, "DROPOUTS %u   DSP CPU %d%%", in->underruns.load(), in->dsp_cpu.load());
    if (!strncmp(key, "play", 4) && key[4] >= '1' && key[4] <= '4' && !key[5]) return put(buf, n, "%s", g_play_labels[in->play_sel[key[4] - '1'].load()]);
    if (!strncmp(key, "play_v", 6) && key[6] >= '1' && key[6] <= '4' && !key[7]) {
        auto pt = xt_index().find(g_play_keys[in->play_sel[key[6] - '1'].load()]);
        return put(buf, n, "%d", pt == xt_index().end() ? 0 : (int)in->raw[g_xt_params[pt->second].idx].load());
    }
    if (!strcmp(key, "dsp_clock")) return put(buf, n, "%d", in->clock.load());
    if (!strcmp(key, "gain")) return put(buf, n, "%d", in->gain.load());
    if (!strcmp(key, "ready")) return put(buf, n, "%d", in->ready.load() ? 1 : 0);
    if (!strcmp(key, "names_done")) return put(buf, n, "%d", in->names_done.load() ? 1 : 0);
    if (!strcmp(key, "display_rev")) return put(buf, n, "%u", in->rev.load());
    if (!strcmp(key, "sound_gen")) return put(buf, n, "%u", in->sound_gen.load());
    if (!strcmp(key, "state")) {
        std::lock_guard<std::mutex> l(in->sm);
        int off = snprintf(buf, n, "{\"state_version\":1,\"bank\":%d,\"preset\":%d,\"gain\":%d,\"clock\":%d,\"p1\":%d,\"p2\":%d,\"p3\":%d,\"p4\":%d", in->bank.load(), in->preset.load(),
                           in->gain.load(), in->clock.load(), in->play_sel[0].load(), in->play_sel[1].load(), in->play_sel[2].load(), in->play_sel[3].load());
        if (off < 0 || off > n - 2) return -1;
        constexpr char singlePrefix[] = ",\"single\":\"";
        constexpr int prefixLength = sizeof singlePrefix - 1;
        constexpr int singleSpace = prefixLength + 2 * kDumpLen + 3;   // closing quote, brace and NUL
        if (in->ready && in->cur.size() == (size_t)kDumpLen && n - off >= singleSpace) {
            Dump d = in->cur;
            for (int i = 0; i < XT_NUM_PARAMS; i++) d[kParamOff + g_xt_params[i].idx] = in->raw[g_xt_params[i].idx].load();
            d[d.size() - 2] = checksum(d);
            memcpy(buf + off, singlePrefix, prefixLength);
            off += prefixLength;
            static const char hx[] = "0123456789abcdef";
            for (uint8_t b : d) { buf[off++] = hx[b >> 4]; buf[off++] = hx[b & 15]; }
            buf[off++] = '"';
        }
        buf[off++] = '}';
        buf[off] = 0;
        return off;
    }
    auto it = xt_index().find(key);
    if (it != xt_index().end()) {
        const xt_param_t &q = g_xt_params[it->second];
        return put(buf, n, "%d", raw_to_value(q, in->raw[q.idx].load()));
    }
    return -1;
}

/* the ring's frames to `out` (interleaved stereo float), silence for what is missing (an underrun) */
void render_float(Inst *in, float *out, int frames) {
    if (!in || !in->ready.load(std::memory_order_acquire)) { memset(out, 0, (size_t)frames * 2 * sizeof(float)); return; }
    uint32_t r = in->rd.load(std::memory_order_relaxed);
    const uint32_t avail = in->wr.load(std::memory_order_acquire) - r;
    const int got = (int)std::min<uint32_t>(avail, (uint32_t)frames);
    for (int i = 0; i < got; i++, r++) {
        out[i * 2] = in->ring[(r & (kRingFrames - 1)) * 2];
        out[i * 2 + 1] = in->ring[(r & (kRingFrames - 1)) * 2 + 1];
    }
    in->rd.store(r, std::memory_order_release);
    if (got < frames) {
        memset(out + got * 2, 0, (size_t)(frames - got) * 2 * sizeof(float));
        in->underruns.fetch_add(1, std::memory_order_relaxed);
    }
}

/* the 1.x API's int16 render (clips at full scale); the native front end takes floats (xenia_render_float) */
void eng_render(void *p, int16_t *out, int frames) {
    float f[2 * 512];
    for (int done = 0; done < frames;) {
        const int n = std::min(frames - done, 512);
        render_float((Inst *)p, f, n);
        for (int i = 0; i < 2 * n; i++) out[2 * done + i] = (int16_t)lrintf(std::max(-32768.0f, std::min(32767.0f, f[i] * 32767.0f)));
        done += n;
    }
}

void eng_song_pos(void *p, double ppq, double bpm, int playing, int /*frames*/) {
    auto* in = static_cast<Inst*>(p);
    if (!in) return;
    const bool valid = ppq >= 0.0 && std::isfinite(ppq) && bpm >= 1.0 && bpm <= 1000.0;
    std::lock_guard<std::mutex> lock(in->qm);
    in->transport = {valid ? ppq : 0.0, valid ? bpm : 0.0,
                     in->rd.load(std::memory_order_relaxed), valid && playing != 0};
}

const mpc_engine_t engine = {eng_create, eng_destroy, eng_midi, eng_set, eng_get, eng_render, nullptr, eng_song_pos};

}  // namespace

extern "C" const mpc_engine_t *mpc_engine(void) { return &engine; }
extern "C" void xenia_render_float(void *p, float *out, int frames) { render_float((Inst *)p, out, frames); }

extern "C" bool xenia_begin_offline(void *p) {
    auto* in = static_cast<Inst*>(p);
    if (!in->ready.load(std::memory_order_acquire)) return false;
    std::unique_lock<std::mutex> lock(in->offline_mutex);
    in->offline_requested.store(true, std::memory_order_release);
    in->offline_changed.wait_for(lock, std::chrono::milliseconds(250), [&] {
        return in->offline_active || in->stop;
    });
    if (!in->offline_active) in->offline_requested.store(false, std::memory_order_release);
    return in->offline_active;
}

extern "C" void xenia_end_offline(void *p) {
    auto* in = static_cast<Inst*>(p);
    std::lock_guard<std::mutex> lock(in->offline_mutex);
    in->offline_requested.store(false, std::memory_order_release);
    in->offline_active = false;
    in->offline_changed.notify_all();
}

extern "C" void xenia_render_offline(void *p, float *out, int frames) {
    auto* in = static_cast<Inst*>(p);
    {
        std::unique_lock<std::mutex> lock(in->offline_mutex);
        if (in->offline_active) {
            const uint32_t rd = in->rd.load(std::memory_order_relaxed);
            in->offline_target = rd + static_cast<uint32_t>(frames);
            in->offline_changed.notify_all();
            in->offline_changed.wait_for(lock, std::chrono::milliseconds(250), [&] {
                return !in->offline_active || in->stop || in->wr.load(std::memory_order_acquire) - rd >= static_cast<uint32_t>(frames);
            });
        }
    }
    render_float(in, out, frames);
}
