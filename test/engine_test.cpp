// Engine-level test through the same interface the wrapper uses (mpc_engine): boots the Microwave XT ROM found in
// <dir>/roms, plays notes, changes bank and preset, moves parameters, checks the state chunk fits the wrapper's buffer and restores.
// usage: xenia_engine_test <data dir with roms/> [seconds of audio per phase]
extern "C" {
#include "engine.h"
}
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#ifdef __linux__
#include <filesystem>
#endif

static int fails = 0;
#define CHECK(c, ...) do { if (c) printf("ok   " __VA_ARGS__); else { printf("FAIL " __VA_ARGS__); fails++; } printf("\n"); } while (0)

static std::string get(const mpc_engine_t *e, void *i, const char *k) {
    char b[8192] = {0};
    if (e->get_param(i, k, b, sizeof b) <= 0) return "";
    return b;
}

static double render_rms(const mpc_engine_t *e, void *i, double secs, double *peak = nullptr)
{
    int16_t buf[256];
    double sq = 0, pk = 0; long n = 0;
    const int blocks = (int)(secs * 44100 / 128);
    auto t0 = std::chrono::steady_clock::now();
    for (int b = 0; b < blocks; b++) {
        e->render(i, buf, 128);
        for (int k = 0; k < 256; k++) { double v = buf[k] / 32768.0; sq += v * v; if (fabs(v) > pk) pk = fabs(v); n++; }
        // pace like a host would, or the emulator thread never gets ahead of the ring
        std::this_thread::sleep_until(t0 + std::chrono::microseconds((long)((b + 1) * 128 * 1e6 / 44100)));
    }
    if (peak) *peak = pk;
    return sqrt(sq / n);
}

/* a note's character: rms and brightness (rms of the first difference over rms), so two different sounds can be told apart */
static void render_sig(const mpc_engine_t *e, void *i, double secs, double *rms, double *bright)
{
    int16_t buf[256];
    double sq = 0, dq = 0, prev = 0; long n = 0;
    const int blocks = (int)(secs * 44100 / 128);
    auto t0 = std::chrono::steady_clock::now();
    for (int b = 0; b < blocks; b++) {
        e->render(i, buf, 128);
        for (int k = 0; k < 256; k += 2) { double v = buf[k] / 32768.0; sq += v * v; dq += (v - prev) * (v - prev); prev = v; n++; }
        std::this_thread::sleep_until(t0 + std::chrono::microseconds((long)((b + 1) * 128 * 1e6 / 44100)));
    }
    *rms = sqrt(sq / n);
    *bright = *rms > 1e-6 ? sqrt(dq / n) / *rms : 0;
}

static bool wait_ready(const mpc_engine_t *e, void *i, int seconds)
{
    for (int w = 0; w < seconds * 10; w++) {
        const std::string s = get(e, i, "loading_status");
        if (s.rfind("Ready", 0) == 0 || s.rfind("No ", 0) == 0 || s.find("failed") != std::string::npos) return s.rfind("Ready", 0) == 0;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
}

#ifdef __linux__
static int test_log_lifetime(const char *dir)
{
    namespace fs = std::filesystem;
    const char *log = std::getenv("XENIA_LOG");
    if (!log || !fs::path(log).is_absolute()) {
        std::fprintf(stderr, "Set XENIA_LOG to an absolute path for this test.\n");
        return 2;
    }
    const auto count_log_fds = [log] {
        int count = 0;
        for (const auto &fd : fs::directory_iterator("/proc/self/fd")) {
            std::error_code error;
            if (fs::read_symlink(fd, error) == log) ++count;
        }
        return count;
    };
    const auto *engine = mpc_engine();
    for (int cycle = 0; cycle < 3; ++cycle) {
        CHECK(count_log_fds() == 0, "no log before either instance");
        void *first = engine->create(dir);
        void *second = engine->create(dir);
        CHECK(count_log_fds() == 1, "two instances share one log descriptor");
        engine->destroy(cycle % 2 == 0 ? first : second);
        CHECK(count_log_fds() == 1, "the surviving instance retains its log descriptor");
        engine->destroy(cycle % 2 == 0 ? second : first);
        CHECK(count_log_fds() == 0, "the last instance closes the log descriptor");
    }
    return fails ? 1 : 0;
}
#endif

int main(int argc, char **argv)
{
#ifdef __linux__
    if (argc == 3 && !std::strcmp(argv[1], "--log-lifetime")) return test_log_lifetime(argv[2]);
#endif
    if (argc < 2) { fprintf(stderr, "usage: %s <data dir> [seconds]\n", argv[0]); return 2; }
    const double secs = argc > 2 ? atof(argv[2]) : 1.5;
    const mpc_engine_t *e = mpc_engine();
    CHECK(e != nullptr, "mpc_engine()");
    void *i = e->create(argv[1]);
    CHECK(i != nullptr, "create");

    auto t0 = std::chrono::steady_clock::now();
    const bool up = wait_ready(e, i, 180);
    printf("boot took %.1f s: ROM %s, status \"%s\"\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(),
           get(e, i, "rom_name").c_str(), get(e, i, "loading_status").c_str());
    CHECK(up, "boot finished");
    if (!up) { e->destroy(i); printf("FAILED\n"); return 1; }
    printf("preset %s \"%s\" bank \"%s\"\n", get(e, i, "preset").c_str(), get(e, i, "preset_name").c_str(), get(e, i, "bank_name").c_str());

    double pk = 0;
    const double idle = render_rms(e, i, 1.5);
    CHECK(idle < 0.001, "silent before any note (rms %.5f)", idle);
    uint8_t on[3] = {0x90, 60, 100}, off[3] = {0x80, 60, 0};
    e->midi(i, on, 3);
    double rms = render_rms(e, i, secs, &pk);
    CHECK(rms > 0.0005, "note 60 -> rms %.4f peak %.3f", rms, pk);
    e->midi(i, off, 3);
    render_rms(e, i, 1.0);
    printf("stats: %s\n", get(e, i, "engine_stats").c_str());

    // names of the ROM's sounds arrive in the background
    for (int w = 0; w < 600 && get(e, i, "patch_slot_30").size() <= 4; w++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(get(e, i, "patch_slot_1").size() > 4, "tile 1 \"%s\", tile 2 \"%s\"", get(e, i, "patch_slot_1").c_str(), get(e, i, "patch_slot_2").c_str());

    // every ROM name of both banks should arrive (the harvester re-scans for dropped dumps)
    {
        auto missing = [&]() {
            int m = 0;
            for (int pg = 0; pg < 4; pg++) {
                for (int k = 1; k <= 30 && pg * 30 + k <= 100; k++)
                    if (get(e, i, ("patch_slot_" + std::to_string(k)).c_str()).size() <= 4) m++;
                if (pg < 3) e->set_param(i, "patch_page_next", "1");
            }
            for (int pg = 0; pg < 3; pg++) e->set_param(i, "patch_page_prev", "1");
            return m;
        };
        int miss_a = missing();
        for (int w = 0; w < 120 && miss_a > 0; w++) { std::this_thread::sleep_for(std::chrono::seconds(1)); miss_a = missing(); }
        e->set_param(i, "bank_index", "1");
        render_rms(e, i, 0.3);
        int miss_b = missing();
        for (int w = 0; w < 60 && miss_b > 0; w++) { std::this_thread::sleep_for(std::chrono::seconds(1)); miss_b = missing(); }
        e->set_param(i, "bank_index", "0");
        render_rms(e, i, 0.3);
        CHECK(miss_a == 0 && miss_b == 0, "all ROM names arrived (still missing: bank A %d, bank B %d)", miss_a, miss_b);
    }

    // another preset sounds and changes the name
    std::string n0 = get(e, i, "preset_name");
    e->set_param(i, "preset", "17");
    render_rms(e, i, 0.5);
    std::string n1 = get(e, i, "preset_name");
    CHECK(get(e, i, "preset") == "17" && n1 != n0, "preset 17 -> \"%s\" (was \"%s\")", n1.c_str(), n0.c_str());
    e->midi(i, on, 3);
    rms = render_rms(e, i, secs, &pk);
    e->midi(i, off, 3);
    CHECK(rms > 0.0005, "preset 17 note -> rms %.4f peak %.3f", rms, pk);

    // the sound's parameters followed the load: the cutoff read back is the patch's own, and a write sticks
    const std::string cut_patch = get(e, i, "F1Cutoff");
    e->set_param(i, "F1Cutoff", "20");
    render_rms(e, i, 0.2);
    CHECK(get(e, i, "F1Cutoff") == "20" && cut_patch != "", "F1Cutoff %s -> %s", cut_patch.c_str(), get(e, i, "F1Cutoff").c_str());
    e->midi(i, on, 3);
    double rms_dark = render_rms(e, i, secs);
    e->set_param(i, "F1Cutoff", "127");
    render_rms(e, i, 0.2);
    double rms_open = render_rms(e, i, secs);
    e->midi(i, off, 3);
    CHECK(rms_dark != rms_open, "cutoff 20 rms %.4f, cutoff 127 rms %.4f", rms_dark, rms_open);

    // bank change
    e->set_param(i, "bank_index", "1");
    render_rms(e, i, 0.5);
    CHECK(get(e, i, "bank_index") == "1", "bank_index 1 -> \"%s\" / \"%s\"", get(e, i, "bank_name").c_str(), get(e, i, "preset_name").c_str());

    // Bank Select stays pending until a Program Change can select a sound in that bank.
    uint8_t select_a[3] = {0xb0, 0, 0};
    uint8_t invalid_pc[2] = {0xc0, 110};
    e->midi(i, select_a, 3);
    CHECK(get(e, i, "bank_index") == "1", "MIDI Bank Select alone leaves bank B selected");
    e->midi(i, invalid_pc, 2);
    CHECK(get(e, i, "bank_index") == "1" && get(e, i, "preset") == "17", "an out-of-range MIDI program leaves the sound selected");
    uint8_t high_pc[2] = {0xc0, 75};
    e->midi(i, high_pc, 2);
    CHECK(get(e, i, "bank_index") == "0" && get(e, i, "preset") == "75" &&
          get(e, i, "patch_page_text") == "PAGE 3 / 4" && get(e, i, "patch_slot_16_on") == "1",
          "MIDI Program Change applies the pending bank and moves to the selected tile");
    render_rms(e, i, 0.5);
    uint8_t select_b[3] = {0xb0, 0, 1};
    uint8_t pc[2] = {0xc0, 5};
    e->midi(i, select_b, 3);
    e->midi(i, pc, 2);
    render_rms(e, i, 0.5);
    CHECK(get(e, i, "preset") == "5", "program change 5 -> preset %s \"%s\"", get(e, i, "preset").c_str(), get(e, i, "preset_name").c_str());

    // BANKS page tiles
    CHECK(get(e, i, "bank_slot_1") == "BANK A" && get(e, i, "bank_slot_2_on") == "1" && get(e, i, "bank_slot_1_on") == "0", "bank tiles %s/%s",
          get(e, i, "bank_slot_1").c_str(), get(e, i, "bank_slot_2").c_str());
    e->set_param(i, "patch_slot_3", "1");
    render_rms(e, i, 0.5);
    CHECK(get(e, i, "preset") == "2" && get(e, i, "patch_slot_3_on") == "1", "patch tile 3 -> preset %s \"%s\"", get(e, i, "preset").c_str(), get(e, i, "patch_slot_3").c_str());
    e->set_param(i, "patch_page_next", "1");
    CHECK(get(e, i, "patch_page_text") == "PAGE 2 / 4" && get(e, i, "patch_slot_1").rfind("031", 0) == 0, "page 2: %s, first tile \"%s\"", get(e, i, "patch_page_text").c_str(), get(e, i, "patch_slot_1").c_str());
    e->set_param(i, "bank_slot_1", "1");
    render_rms(e, i, 0.5);
    CHECK(get(e, i, "bank_index") == "0", "bank tile 1 -> bank %s", get(e, i, "bank_index").c_str());

    // different presets must sound different (not just carry other names)
    {
        double r[4], br[4];
        for (int k = 0; k < 4; k++) {
            e->set_param(i, "bank_index", "0");
            e->set_param(i, "preset", std::to_string(k * 7).c_str());
            render_rms(e, i, 0.6);
            e->midi(i, on, 3);
            render_rms(e, i, 0.3);
            render_sig(e, i, 1.0, &r[k], &br[k]);
            e->midi(i, off, 3);
            render_rms(e, i, 1.0);
            printf("     preset %d \"%s\": rms %.4f brightness %.4f\n", k * 7, get(e, i, "preset_name").c_str(), r[k], br[k]);
        }
        int distinct = 0;
        for (int k = 1; k < 4; k++) { bool d = true; for (int j = 0; j < k; j++) if (fabs(br[k] - br[j]) < 0.02 * br[j]) d = false; distinct += d; }
        CHECK(distinct >= 2, "presets 0/7/14/21 sound different (%d of 3 distinct from the earlier ones)", distinct);
    }

    // the stepper arrows send preset_next/preset_prev/bank_next/bank_prev (1 on press)
    e->set_param(i, "preset", "98");
    render_rms(e, i, 0.3);
    e->set_param(i, "preset_next", "1");
    render_rms(e, i, 0.3);
    const std::string pn1 = get(e, i, "preset_name");
    e->set_param(i, "preset_next", "1");
    render_rms(e, i, 0.3);
    CHECK(get(e, i, "preset") == "0" && get(e, i, "preset_name") != pn1, "preset_next 98 -> 99 -> 0 (wrap) \"%s\"", get(e, i, "preset_name").c_str());
    e->set_param(i, "preset_prev", "1");
    render_rms(e, i, 0.3);
    CHECK(get(e, i, "preset") == "99", "preset_prev 0 -> %s", get(e, i, "preset").c_str());
    const std::string b0 = get(e, i, "bank_index");
    e->set_param(i, "bank_next", "1");
    render_rms(e, i, 0.3);
    CHECK(get(e, i, "bank_index") != b0, "bank_next %s -> %s", b0.c_str(), get(e, i, "bank_index").c_str());
    e->midi(i, on, 3);
    rms = render_rms(e, i, secs, &pk);
    e->midi(i, off, 3);
    CHECK(rms > 0.0005, "sound after stepping rms %.4f", rms);

    // the assignable PLAY knobs: knob 1 starts on the filter cutoff, a popup change retargets it
    CHECK(get(e, i, "play1") == "Filter 1 Cutoff", "play1 target \"%s\"", get(e, i, "play1").c_str());
    e->set_param(i, "play_v1", "33");
    render_rms(e, i, 0.2);
    CHECK(get(e, i, "F1Cutoff") == "33" && get(e, i, "play_v1") == "33", "play_v1 33 -> F1Cutoff %s", get(e, i, "F1Cutoff").c_str());
    e->set_param(i, "play1", get(e, i, "play2").c_str());           // same target as knob 2 (the resonance)
    e->set_param(i, "play_v1", "55");
    render_rms(e, i, 0.2);
    CHECK(get(e, i, "F1Resonance") == "55" && get(e, i, "play_v2") == "55", "play1 retargeted -> F1Resonance %s", get(e, i, "F1Resonance").c_str());

    // INIT PATCH: every exposed parameter at its table default
    e->set_param(i, "init_patch", "1");
    render_rms(e, i, 1.0);
    CHECK(get(e, i, "F1Cutoff") == "127", "INIT -> F1Cutoff %s", get(e, i, "F1Cutoff").c_str());

    // state
    e->set_param(i, "preset", "9");
    render_rms(e, i, 0.5);
    e->set_param(i, "F1Resonance", "77");
    render_rms(e, i, 0.3);
    const std::string res0 = get(e, i, "F1Resonance"), bank0 = get(e, i, "bank_index"), pre0 = get(e, i, "preset");
    std::string st = get(e, i, "state");
    CHECK(!st.empty() && st.size() < 8000, "state %zu bytes (wrapper buffer 8192)", st.size());
    const size_t single = st.find(",\"single\":\"");
    const bool complete = single != std::string::npos && st.size() == single + 11 + 530 + 2 &&
                          st.compare(st.size() - 2, 2, "\"}") == 0;
    CHECK(complete, "state closes the single-dump string and the JSON object");
    if (complete) {
        std::string exact(st.size() + 1, '\0');
        const int length = e->get_param(i, "state", exact.data(), (int)exact.size());
        CHECK(length == (int)st.size() && exact.compare(0, st.size(), st) == 0 && exact.back() == '\0',
              "state fits an exact-size buffer");
        std::string shortBuffer(st.size(), 'x');
        const int shortLength = e->get_param(i, "state", shortBuffer.data(), (int)shortBuffer.size() - 1);
        CHECK(shortLength == (int)single + 1 && shortBuffer.compare(0, single + 1, st.substr(0, single) + "}") == 0 &&
              shortBuffer[shortLength] == '\0' && shortBuffer.back() == 'x', "short state buffer gets a valid header only");
        st.erase(st.size() - 2, 1);   // older Xenia builds omitted the closing quote of the dump
    }
    e->destroy(i);
    i = e->create(argv[1]);
    e->set_param(i, "state", st.c_str());      // while booting
    CHECK(wait_ready(e, i, 180), "second boot");
    render_rms(e, i, 1.0);
    CHECK(get(e, i, "F1Resonance") == res0 && get(e, i, "bank_index") == bank0 && get(e, i, "preset") == pre0, "state restored F1Resonance %s bank %s preset %s",
          get(e, i, "F1Resonance").c_str(), get(e, i, "bank_index").c_str(), get(e, i, "preset").c_str());
    e->destroy(i);
    printf(fails ? "FAILED\n" : "PASSED\n");
    return fails ? 1 : 0;
}
