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
#include "xenia_audio.h"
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
#include <deque>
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
constexpr int kTargetFill = 1024;                // frames the emulator thread keeps queued (~23 ms)
constexpr int kBanks = 2, kPerBank = 100, kPatchSlots = 30, kDumpLen = 265;   // kBanks: the ROM's banks A and B (user banks follow)
constexpr int kBankTiles = 10, kMaxBanks = 64, kMaxPerBank = 256;
constexpr int kNameOff = 247, kNameLen = 16;     // in a single dump including its sysex header
constexpr int kParamOff = 7;                     // first parameter byte of a single dump
constexpr int kEditBuffer = 0x30;                // LocationH::SingleEditBufferMultiMode, location 0 = part 1: what dumps are stored with
constexpr int kEditBufferSingle = 0x20;          // ...SingleEditBufferSingleMode. The XT ignores a dump to the other mode's buffer, and
                                                 // which mode it boots in depends on the ROM: asked at boot, sends are addressed to match
constexpr int kDeviceId = 0x7f;                  // omni

using Dump = std::vector<uint8_t>;

FILE *g_log = nullptr;
void xlog(const char *fmt, ...) {
    if (!g_log) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
}

/* CPU ticks used so far by every thread of this process named "DSP" (gearmulator's emulator threads); polled every ~2 s */
long dsp_thread_ticks() {
    long total = 0;
    DIR *d = opendir("/proc/self/task");
    if (!d) return 0;
    while (struct dirent *e = readdir(d)) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        char path[64], line[512];
        snprintf(path, sizeof path, "/proc/self/task/%s/comm", e->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        const bool dsp = fgets(line, sizeof line, f) && strncmp(line, "DSP", 3) == 0;
        fclose(f);
        if (!dsp) continue;
        snprintf(path, sizeof path, "/proc/self/task/%s/stat", e->d_name);
        f = fopen(path, "r");
        if (!f) continue;
        if (fgets(line, sizeof line, f)) {
            const char *q = strrchr(line, ')');
            unsigned long ut = 0, st = 0;
            if (q && sscanf(q + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &ut, &st) == 2) total += (long)(ut + st);
        }
        fclose(f);
    }
    closedir(d);
    return total;
}

enum CmdType : uint8_t { C_MIDI, C_PARAM, C_PRESET, C_PANIC, C_LOADDUMP, C_INIT };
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

/* Offline render (bounce / export): the host calls faster than real time, so the emulator renders on demand and the audio thread
 * waits for it. MIDI is placed on the ring's sample clock, kTargetFill frames ahead, the same delay as live playback. */
struct BounceEvent { uint32_t frame; Cmd cmd; };
struct Bounce {
    std::mutex mutex;
    std::condition_variable changed;
    std::atomic<bool> active{false}, resetNotes{false};
    bool parked = false;                  // the emulator thread has left the live loop
    uint32_t until = 0, blockStart = 0;
    double fraction = 0;
    std::deque<BounceEvent> events;
};

struct Inst {
    std::string dir;
    std::thread th;
    std::atomic<bool> stop{false}, ready{false}, failed{false}, names_done{false};

    /* audio ring: written by the emulator thread, drained by render() */
    std::vector<float> ring = std::vector<float>(kRingFrames * 2);     // float: a loud sound may pass full scale (no clipping here)
    std::atomic<uint32_t> wr{0}, rd{0};
    std::atomic<uint32_t> underruns{0}, blocks{0};
    std::atomic<int> dsp_cpu{0};

    /* host -> emulator */
    std::mutex qm;
    std::vector<Cmd> q;
    Bounce bounce;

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

/* Which play mode the XT is in: it answers with F0 3E 0E <dev> 17 <0 single, 1 multi> F7 */
synthLib::SMidiEvent request_mode() {
    return sysex_event({0xf0, 0x3e, 0x0e, kDeviceId, (uint8_t)xt::SysexCommand::ModeRequest, 0xf7});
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
    // Gen2 big.LITTLE (Live III: A55 0-3, A76 4-7): the fast cores minus MPC's "Audio Processing" core; 2-3x less CPU than
    // wandering onto the A55s (measured 2026-11-03, mpc-vst-plugins docs/EMULATOR_PORTS.md). No-op on same-speed CPUs.
    fastcores::pin_this_thread();
    int nice_val = 5;                      // the emulator thread yields to MPC's own audio and UI threads
    if (const char *e = getenv("XENIA_NICE")) nice_val = atoi(e);
    if (nice_val) setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), nice_val);
}

/* The sound the host last asked for; the dump arrives from the device (or its cache) some blocks later */
struct Want { bool active = false; int bank = 0, prog = 0; int waited = 0; };

void apply_loaded(Inst *in, const Dump &d, int bank, int prog) {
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
    if (bank >= 0) { in->bank = bank; in->preset = prog; }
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
bool sound_known(Inst *in, int b, int q) { return b < kBanks ? in->have[b][q] : q < bank_count(in, b); }   // sm held for ROM banks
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
        plugin->setMidiClockEnabled(false);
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
    // Gen2: each emulator thread on a core of its own (DSP A, this thread, MC68331). Sharing the fast-core mask, this thread
    // often waited on the others' core (in MPC 2026-11-03: 9% -> <2% of a core once separate). No-op on same-speed CPUs.
    if (fastcores::pin_named("DSP A", 0)) { fastcores::pin_named("MC68331", 2); fastcores::pin_this_to(1); xlog("[emu] threads on separate fast cores"); }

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
    long last_ticks = 0;
    auto last_t = std::chrono::steady_clock::now();
    uint32_t block_no = 0;
    // The name scan keeps the XT sending dumps for ~4 s; notes that reach it meanwhile can be lost (silence) or their note off can
    // (a hung note). So the names are cached per ROM (<data dir>/rom-names.cache, keyed by a hash of the ROM) and the scan runs
    // only once per ROM, pausing for ~2 s after any note.
    int64_t last_note_block = -100000;
    // A project's sound given before the boot waits for the firmware's first answer (sent at once, the not-yet-running XT dropped it
    // and the edit buffer stayed in its power-on state: silence).
    Dump deferred;

    int edit_buf = kEditBuffer;
    bool mode_known = false;
    auto send_sound = [&](Dump d) {                  // (the address is outside the checksum)
        d[5] = (uint8_t)edit_buf;
        plugin->addMidiEvent(dump_event(d));
    };

    auto ask_for_sound = [&](int bank, int prog) {
        want.active = true; want.bank = bank; want.prog = prog; want.waited = 0;
        xlog("[sound] request single %d/%d", bank, prog);
        plugin->addMidiEvent(request_single(bank, prog));
    };

    auto produce = [&](bool to_ring, const std::vector<BounceEvent> *timed = nullptr) {
        std::vector<Cmd> cmds;
        { std::lock_guard<std::mutex> l(in->qm); cmds.swap(in->q); }
        if (in->bounce.resetNotes.exchange(false))       // a take ended: nothing of it may keep sounding
            for (uint8_t cc : {64, 123, 120})
                for (uint8_t ch = 0; ch < 16; ch++)
                    plugin->addMidiEvent(synthLib::SMidiEvent(synthLib::MidiEventSource::Host, (uint8_t)(0xb0 | ch), cc, 0));
        for (auto &c : cmds) {
            switch (c.type) {
            case C_MIDI: {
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
                apply_loaded(in, c.dump, -1, 0);
                if (!in->ready.load()) { deferred = c.dump; break; }   // the firmware may not be up yet: sent when it first answers
                want.active = false;
                send_sound(c.dump);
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
        if (timed)
            for (const auto &t : *timed) {
                synthLib::SMidiEvent ev(synthLib::MidiEventSource::Host, t.cmd.m[0], t.cmd.m[1], t.cmd.m[2]);
                ev.offset = (uint32_t)std::max(0, (int32_t)(t.frame - in->wr.load(std::memory_order_relaxed)));
                plugin->addMidiEvent(ev);
                if ((t.cmd.m[0] & 0xe0) == 0x80) last_note_block = block_no;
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
        if (!harvest_done && !want.active && (int64_t)block_no - last_note_block > 690 && (block_no & 3) == 0) {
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
        if (want.active && ++want.waited % 200 == 0) { xlog("[sound] still waiting for %d/%d", want.bank, want.prog); if (!mode_known) plugin->addMidiEvent(request_mode()); plugin->addMidiEvent(request_single(want.bank, want.prog)); }

        plugin->process(inputs, outputs, kBlock, 120.0f, 0.0f, false, false);
        block_no++;

        midiOut.clear();
        plugin->getMidiOut(midiOut);
        for (auto &e : midiOut) {
            const auto &sx = e.sysex;
            if (sx.size() == 7 && sx[0] == 0xf0 && sx[1] == 0x3e && sx[2] == 0x0e && sx[4] == (uint8_t)xt::SysexCommand::ModeDump) {
                const int buf = sx[5] ? kEditBuffer : kEditBufferSingle;
                if (!mode_known || buf != edit_buf) xlog("[emu] %s mode", sx[5] ? "multi" : "single");
                const bool moved = buf != edit_buf;
                edit_buf = buf;
                mode_known = true;
                if (moved && !want.active) {             // a sound already sent went to the wrong buffer: send it again
                    Dump cur;
                    { std::lock_guard<std::mutex> l(in->sm); cur = in->cur; }
                    if (cur.size() == (size_t)kDumpLen) send_sound(cur);
                }
                continue;
            }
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
                    send_sound(deferred);
                    apply_loaded(in, deferred, -1, 0);
                    deferred.clear();
                } else {
                    Dump d(sx.begin(), sx.end());
                    d[5] = kEditBuffer;
                    d[6] = 0;
                    d[d.size() - 2] = checksum(d);
                    send_sound(d);
                    apply_loaded(in, d, bank, prog);
                }
            }
        }

        if (!to_ring) return;
        const float g = in->gain.load() / 100.0f;      // full scale = 1.0; above it passes on, only a runaway value is held at +-8
        uint32_t w = in->wr.load(std::memory_order_relaxed);
        for (int i = 0; i < kBlock; i++) {
            in->ring[(w & (kRingFrames - 1)) * 2] = std::max(-8.0f, std::min(8.0f, outl[i] * g));
            in->ring[(w & (kRingFrames - 1)) * 2 + 1] = std::max(-8.0f, std::min(8.0f, outr[i] * g));
            w++;
        }
        in->wr.store(w, std::memory_order_release);
    };

    if (const char *m = getenv("XENIA_XT_MODE"))     // tests: the play mode another ROM boots in ("single" or "multi")
        plugin->addMidiEvent(sysex_event({0xf0, 0x3e, 0x0e, kDeviceId, (uint8_t)xt::SysexCommand::ModeDump, (uint8_t)(m[0] == 's' ? 0 : 1), 0xf7}));

    // first sound, and a short run so the ring starts full
    // (a user bank's sound comes from a project's state as a held dump: the first request only waits for the firmware)
    plugin->addMidiEvent(request_mode());   // before the sound request: the answer says where the sound goes
    ask_for_sound(in->bank.load() < kBanks ? in->bank.load() : 0, in->bank.load() < kBanks ? in->preset.load() : 0);
    in->set_status("Warming up...");
    // (the first sound's edit buffer must have arrived, or the first notes play the ROM's power-on state: silence)
    for (int i = 0; (i < kTargetFill / kBlock + 2 || (want.active && i < 4000)) && !in->stop; i++) produce(true);
    in->ready = true;
    in->set_status("Ready - ROM loaded");
    xlog("[emu] ready");

    auto &bounce = in->bounce;
    std::vector<BounceEvent> timed;
    while (!in->stop) {
        if (bounce.active.load(std::memory_order_acquire)) {
            std::unique_lock<std::mutex> lock(bounce.mutex);
            if (!bounce.parked) {
                lock.unlock();
                // let what is already queued (a sound dump, parameters) reach the XT before the take's sample clock starts
                for (int i = 0; i < 32 && !in->stop && bounce.active; i++) produce(false);
                lock.lock();
                bounce.parked = true;
                bounce.changed.notify_all();
            }
            bounce.changed.wait(lock, [&] {
                return in->stop || !bounce.active || !bounce.parked || (int32_t)(bounce.until - in->wr.load()) > 0;
            });
            if (in->stop || !bounce.active || !bounce.parked) continue;
            const uint32_t start = in->wr.load();
            timed.clear();
            while (!bounce.events.empty() && (int32_t)(bounce.events.front().frame - start) < kBlock) {
                timed.push_back(std::move(bounce.events.front()));
                bounce.events.pop_front();
            }
            lock.unlock();
            produce(true, &timed);
            lock.lock();
            bounce.changed.notify_all();
            continue;
        }
        const uint32_t fill = in->wr.load(std::memory_order_relaxed) - in->rd.load(std::memory_order_acquire);
        if (fill >= (uint32_t)kTargetFill || fill + kBlock > (uint32_t)kRingFrames) {
            std::this_thread::sleep_for(std::chrono::microseconds(500));
            continue;
        }
        const int want_clock = in->clock.load();
        if (want_clock != applied_clock) {
            dev->setDspClockPercent((uint32_t)want_clock);
            applied_clock = want_clock;
        }
        produce(true);
        in->blocks.fetch_add(1, std::memory_order_relaxed);

        if ((block_no % 690) == 0) {         // ~2 s
            const auto now = std::chrono::steady_clock::now();
            const long tk = dsp_thread_ticks();
            const double dt = std::chrono::duration<double>(now - last_t).count();
            if (dt > 0.1) in->dsp_cpu = (int)((tk - last_ticks) / 100.0 / dt * 100.0);
            last_ticks = tk;
            last_t = now;
        }
    }
    xlog("[emu] stopping");
    plugin.reset();
    dev.reset();
}

/* ------------------------------------------------------------------ the engine interface */

void *eng_create(const char *dir) {
    if (!g_log) g_log = fopen(getenv("XENIA_LOG") ? getenv("XENIA_LOG") : "/tmp/xenia.log", "a");     // small: boot, sound changes, dumps
    Inst *in = new Inst();
    in->dir = dir ? dir : "";
    for (auto &r : in->raw) r.store(0);
    for (int i = 0; i < 4; i++) in->play_sel[i] = g_play_default[i];
    for (int i = 0; i < XT_NUM_PARAMS; i++) in->raw[g_xt_params[i].idx].store((uint8_t)g_xt_params[i].def);
    load_user_banks(in);
    in->th = std::thread(emu_main, in);
    return in;
}

void eng_destroy(void *p) {
    Inst *in = (Inst *)p;
    if (!in) return;
    {
        std::lock_guard<std::mutex> l(in->bounce.mutex);
        in->stop = true;
        in->bounce.changed.notify_all();
    }
    if (in->th.joinable()) in->th.join();
    delete in;
}

void select_sound(Inst *in, int bank, int prog);

void eng_midi(void *p, const uint8_t *msg, int len) {
    Inst *in = (Inst *)p;
    if (!in || len < 1 || len > 3 || msg[0] < 0x80 || msg[0] >= 0xf0) return;
    const uint8_t st = msg[0] & 0xf0;
    if (st == 0xc0 && len >= 2) {                         // program change: a sound of the current bank
        if (msg[1] < bank_count(in, in->bank.load())) select_sound(in, in->bank.load(), msg[1]);
        return;
    }
    if (st == 0xb0 && len >= 3 && msg[1] == 0) {          // bank select MSB: bank A / B, takes effect with the next program change
        if (msg[2] < nbanks(in)) in->bank = msg[2];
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

void select_sound(Inst *in, int bank, int prog) {
    bank = std::max(0, std::min(nbanks(in) - 1, bank));
    prog = std::max(0, std::min(bank_count(in, bank) - 1, prog));
    in->bank = bank;
    in->preset = prog;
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
    auto num = [&](const char *k, int def) {
        const char *q = strstr(s, k);
        return q ? atoi(q + strlen(k)) : def;
    };
    in->bank = std::max(0, std::min(nbanks(in) - 1, num("\"bank\":", 0)));
    in->preset = std::max(0, std::min(bank_count(in, in->bank) - 1, num("\"preset\":", 0)));
    in->page = in->preset / kPatchSlots;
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
        if (atoi(val) && b < nbanks(in)) { select_sound(in, b, b == in->bank ? in->preset.load() : 0); in->page = in->preset / kPatchSlots; }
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
    if (!strcmp(key, "preset")) { select_sound(in, in->bank, atoi(val)); in->page = in->preset / kPatchSlots; return; }
    if (!strcmp(key, "bank_index")) {
        const int b = std::max(0, std::min(nbanks(in) - 1, atoi(val)));
        if (b != in->bank) { select_sound(in, b, std::min(in->preset.load(), bank_count(in, b) - 1)); in->page = in->preset / kPatchSlots; in->bpage = b / kBankTiles; }
        return;
    }
    // the stepper arrows send these verbs (momentary, 1 on press); step with wrap-around
    if (!strcmp(key, "preset_next") || !strcmp(key, "preset_prev")) {
        if (atoi(val)) {
            const int cnt = bank_count(in, in->bank), d = !strcmp(key, "preset_next") ? 1 : cnt - 1;
            select_sound(in, in->bank, (in->preset + d) % cnt);
            in->page = in->preset / kPatchSlots;
        }
        return;
    }
    if (!strcmp(key, "bank_next") || !strcmp(key, "bank_prev")) {
        if (atoi(val)) {
            const int nb = nbanks(in), b = (in->bank + (!strcmp(key, "bank_next") ? 1 : nb - 1)) % nb;
            select_sound(in, b, std::min(in->preset.load(), bank_count(in, b) - 1));
            in->page = in->preset / kPatchSlots;
            in->bpage = b / kBankTiles;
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
                select_sound(in, r / kMaxPerBank, r % kMaxPerBank);
                in->page = in->preset / kPatchSlots;
                in->bpage = in->bank / kBankTiles;
            }
        }
        return;
    }
    if (!strcmp(key, "all_notes_off")) { if (atoi(val)) { Cmd c; c.type = C_PANIC; in->push(std::move(c)); } return; }
    if (!strcmp(key, "init_patch")) { if (atoi(val)) { Cmd c; c.type = C_INIT; in->push(std::move(c)); } return; }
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
    if (!strcmp(key, "state")) {
        std::lock_guard<std::mutex> l(in->sm);
        int off = put(buf, n, "{\"state_version\":1,\"bank\":%d,\"preset\":%d,\"gain\":%d,\"clock\":%d,\"p1\":%d,\"p2\":%d,\"p3\":%d,\"p4\":%d", in->bank.load(), in->preset.load(),
                      in->gain.load(), in->clock.load(), in->play_sel[0].load(), in->play_sel[1].load(), in->play_sel[2].load(), in->play_sel[3].load());
        if (in->ready && in->cur.size() == (size_t)kDumpLen && off + 540 < n) {
            Dump d = in->cur;
            for (int i = 0; i < XT_NUM_PARAMS; i++) d[kParamOff + g_xt_params[i].idx] = in->raw[g_xt_params[i].idx].load();
            d[d.size() - 2] = checksum(d);
            off += put(buf + off, n - off, ",\"single\":\"");
            static const char hx[] = "0123456789abcdef";
            for (uint8_t b : d) { buf[off++] = hx[b >> 4]; buf[off++] = hx[b & 15]; }
            buf[off] = 0;
        }
        off += put(buf + off, n - off, "}");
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

const mpc_engine_t engine = {eng_create, eng_destroy, eng_midi, eng_set, eng_get, eng_render, nullptr, nullptr};

}  // namespace

extern "C" const mpc_engine_t *mpc_engine(void) { return &engine; }
extern "C" void xenia_render_float(void *p, float *out, int frames) { render_float((Inst *)p, out, frames); }

extern "C" bool xenia_begin_bounce(void *p) {
    Inst *in = (Inst *)p;
    Bounce &b = in->bounce;
    std::unique_lock<std::mutex> lock(b.mutex);
    b.parked = false;
    b.events.clear();
    b.until = in->wr.load();
    b.active.store(true, std::memory_order_release);
    b.changed.notify_all();
    const bool ready = b.changed.wait_for(lock, std::chrono::seconds(10), [&] { return b.parked || in->stop || in->failed; })
                       && b.parked && !in->stop;
    if (ready) {                              // drop the live lookahead: from here on audio is made on demand
        b.until = in->wr.load(std::memory_order_acquire);
        in->rd.store(b.until, std::memory_order_release);
    } else {
        b.active.store(false, std::memory_order_release);
        b.changed.notify_all();
    }
    return ready;
}

extern "C" void xenia_end_bounce(void *p) {
    Inst *in = (Inst *)p;
    Bounce &b = in->bounce;
    std::lock_guard<std::mutex> lock(b.mutex);
    if (!b.active) return;
    b.events.clear();
    b.resetNotes.store(true);
    in->rd.store(in->wr.load(std::memory_order_acquire), std::memory_order_release);
    b.active.store(false, std::memory_order_release);
    b.changed.notify_all();
}

extern "C" void xenia_bounce_block(void *p, double offset) {
    Inst *in = (Inst *)p;
    Bounce &b = in->bounce;
    std::lock_guard<std::mutex> lock(b.mutex);
    const int whole = (int)std::floor(offset);
    b.blockStart = in->rd.load(std::memory_order_relaxed) + kTargetFill + whole;
    b.fraction = offset - whole;
}

extern "C" void xenia_bounce_midi(void *p, const uint8_t *msg, int len, double offset) {
    Inst *in = (Inst *)p;
    if (len < 1 || len > 3 || msg[0] < 0x80 || msg[0] >= 0xf0) return;
    const uint8_t st = msg[0] & 0xf0;
    if (st == 0xc0 || (st == 0xb0 && len >= 3 && (msg[1] == 0 || msg[1] == 32))) { eng_midi(p, msg, len); return; }   // sound changes
    Cmd c;
    c.type = C_MIDI;
    c.m[0] = msg[0];
    c.m[1] = len > 1 ? msg[1] : 0;
    c.m[2] = len > 2 ? msg[2] : 0;
    Bounce &b = in->bounce;
    std::lock_guard<std::mutex> lock(b.mutex);
    const uint32_t frame = b.blockStart + (uint32_t)std::llround(b.fraction + offset);
    if (b.events.size() < 4096) b.events.push_back({frame, std::move(c)});
}

extern "C" bool xenia_render_bounce(void *p, float *out, int frames) {
    Inst *in = (Inst *)p;
    Bounce &b = in->bounce;
    std::unique_lock<std::mutex> lock(b.mutex);
    b.until = in->rd.load(std::memory_order_relaxed) + frames;
    b.changed.notify_all();
    const bool done = b.changed.wait_for(lock, std::chrono::seconds(5), [&] {
        return (int32_t)(in->wr.load(std::memory_order_acquire) - b.until) >= 0 || in->stop || !b.active;
    }) && (int32_t)(in->wr.load() - b.until) >= 0;
    if (done) render_float(in, out, frames);
    else std::fill_n(out, frames * 2, 0.0f);
    return done;
}
