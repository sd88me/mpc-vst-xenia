// Run with MPC_PLUGIN_FOLDER pointing to a test installation containing a Microwave XT ROM.
#include "MpcBounce.h"
#include "mpc_vst2_abi.h"

extern "C" AEffect* VSTPluginMain(audioMasterCallback);

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr int blockSize = 128;
constexpr float threshold = 0.001f;
VstTimeInfo timeInfo{};
VstIntPtr processLevel = 0;

VstIntPtr host(AEffect*, VstInt32 opcode, VstInt32, VstIntPtr, void*, float) {
    switch (opcode) {
    case audioMasterVersion: return 2400;
    case audioMasterGetCurrentProcessLevel: return processLevel;
    case audioMasterGetTime: return reinterpret_cast<VstIntPtr>(&timeInfo);
    case audioMasterGetSampleRate: return static_cast<VstIntPtr>(timeInfo.sampleRate);
    case audioMasterGetBlockSize: return blockSize;
    default: return 0;
    }
}

void dispatch(AEffect* effect, VstInt32 opcode, VstIntPtr value = 0, void* data = nullptr, float opt = 0) {
    effect->dispatcher(effect, opcode, 0, value, data, opt);
}

void start(AEffect* effect, int rate) {
    dispatch(effect, effSetSampleRate, 0, nullptr, static_cast<float>(rate));
    timeInfo.sampleRate = rate;
    dispatch(effect, effSetBlockSize, blockSize);
    dispatch(effect, effMainsChanged, 1);
    dispatch(effect, effStartProcess);
}

void stop(AEffect* effect) {
    dispatch(effect, effStopProcess);
    dispatch(effect, effMainsChanged);
}

void note(AEffect* effect, int offset, int velocity) {
    VstMidiEvent midi{};
    midi.type = kVstMidiType;
    midi.byteSize = sizeof(midi);
    midi.deltaFrames = offset;
    midi.midiData[0] = velocity ? 0x90 : 0x80;
    midi.midiData[1] = 60;
    midi.midiData[2] = static_cast<char>(velocity);
    VstEvents events{};
    events.numEvents = 1;
    events.events[0] = reinterpret_cast<VstEvent*>(&midi);
    dispatch(effect, effProcessEvents, 0, &events);
}

void render(AEffect* effect, int frame, bool playing, std::vector<float>* audio = nullptr) {
    timeInfo.samplePos = frame;
    timeInfo.ppqPos = frame * 2.0 / timeInfo.sampleRate;
    timeInfo.tempo = 120.0;
    timeInfo.flags = kVstTempoValid | kVstPpqPosValid | (playing ? kVstTransportPlaying : 0);
    std::array<float, blockSize> left{}, right{};
    float* outputs[] = {left.data(), right.data()};
    effect->processReplacing(effect, nullptr, outputs, blockSize);
    if (audio) {
        for (int i = 0; i < blockSize; ++i)
            audio->push_back(std::max(std::abs(left[i]), std::abs(right[i])));
    }
}

void preroll(AEffect* effect, int blocks) {
    const auto at = Clock::now();
    for (int i = 0; i < blocks; ++i) {
        render(effect, 0, false);
        if (processLevel == 2)
            std::this_thread::sleep_until(at + std::chrono::microseconds((i + 1) * 128000000LL /
                static_cast<int>(timeInfo.sampleRate)));
    }
}

bool detection() {
    MpcBounce bounce;
    auto restart = [&] { bounce.stop(); bounce.resize(); bounce.start(); bounce.synchronize(); };
    restart();                                   // paced calls after a restart: live
    for (int i = 0; i < 10; ++i) if (bounce.accelerated(i * 1000, 1000)) return false;
    if (bounce.observing()) return false;
    restart();                                   // a burst: a bounce, and it stays one across a pause
    for (int i = 0; i < 3; ++i) if (bounce.accelerated(i * 10, 1000)) return false;
    if (!bounce.accelerated(30, 1000) || !bounce.accelerated(1000000000, 1000)) return false;
    bounce.stop(); bounce.start(); bounce.synchronize();   // a restart without a new block size: live
    return !bounce.accelerated(1010000000, 1000);
}

std::array<int, 3> take(AEffect* effect, int rate, int level, int pauseMs) {
    const std::array<int, 3> notes{0, rate / 2 + 11, rate + 127};
    processLevel = level;
    start(effect, rate);
    preroll(effect, 12);
    std::this_thread::sleep_for(std::chrono::milliseconds(pauseMs));
    std::vector<float> audio;
    const auto at = Clock::now();
    for (int frame = 0; frame < rate + rate / 3; frame += blockSize) {
        for (const int onset : notes) {
            const int release = onset + rate / 10;
            if (onset >= frame && onset < frame + blockSize) note(effect, onset - frame, 100);
            if (release >= frame && release < frame + blockSize) note(effect, release - frame, 0);
        }
        render(effect, frame, true, &audio);
        if (level == 2) {
            std::this_thread::sleep_until(at + std::chrono::microseconds((frame + blockSize) * 1000000LL / rate));
        }
    }
    stop(effect);
    std::array<int, 3> offsets{};
    for (size_t i = 0; i < notes.size(); ++i) {
        const auto first = audio.begin() + notes[i];
        const auto last = first + rate / 10;
        const auto found = std::find_if(first, last, [](float v) { return v >= threshold; });
        offsets[i] = found == last ? -1 : static_cast<int>(found - first);
    }
    std::printf("TAKE rate %d level %d pause_ms %d onsets %d %d %d\n",
        rate, level, pauseMs, offsets[0], offsets[1], offsets[2]);
    return offsets;
}

bool live(AEffect* effect, bool playNote) {
    processLevel = 0;
    start(effect, 44100);
    const auto at = Clock::now();
    std::vector<float> audio;
    for (int i = 0; i < 48; ++i) {
        if (playNote && i == 12) note(effect, 31, 100);
        render(effect, i * blockSize, playNote, &audio);
        std::this_thread::sleep_until(at + std::chrono::microseconds((i + 1) * 128000000LL / 44100));
    }
    stop(effect);
    return (std::any_of(audio.begin(), audio.end(), [](float v) { return v >= threshold; })) == playNote;
}
}

int main() {
    if (!detection()) { std::puts("FAIL detection"); return 2; }
    AEffect* effect = VSTPluginMain(host);
    if (!effect) return 4;
    dispatch(effect, effOpen);
    start(effect, 44100);
    processLevel = 0;
    auto run = [&](double seconds) {             // paced like a host: the engine boots, then works through its queue
        const auto at = Clock::now();
        for (int i = 0; i < static_cast<int>(seconds * 44100 / blockSize); ++i) {
            render(effect, 0, false);
            std::this_thread::sleep_until(at + std::chrono::microseconds((i + 1) * 128000000LL / 44100));
        }
    };
    run(20);
    int init = -1;                               // the plain INIT sound: a short release, so takes do not ring into each other
    for (int i = 0; i < effect->numParams; ++i) {
        char name[256] = "";
        effect->dispatcher(effect, effGetParamName, i, 0, name, 0);
        if (!std::strcmp(name, "INIT")) init = i;
    }
    if (init < 0) { std::puts("FAIL no INIT parameter"); return 5; }
    effect->setParameter(effect, init, 1.0f);
    run(3);
    stop(effect);
    bool ok = live(effect, false);
    for (const int rate : {44100, 48000}) {
        const auto a = take(effect, rate, 4, 0);
        const auto b = take(effect, rate, 0, 150);
        const auto direct = take(effect, rate, 2, 0);
        for (size_t i = 0; i < a.size(); ++i)
            ok &= a[i] >= 0 && b[i] >= 0 && direct[i] >= 0 && std::abs(a[i] - b[i]) < 256
                && std::abs(b[i] - direct[i]) < 384;
    }
    processLevel = 4;
    start(effect, 44100);
    note(effect, 127, 100);
    preroll(effect, 1);
    stop(effect); // Cancel while the note is still queued in the fixed lookahead.
    const bool silentAfterCancel = live(effect, false);
    const bool liveNote = live(effect, true);
    ok &= silentAfterCancel && liveNote;
    std::printf("LIVE silent after abort %d, audible after new note %d\n", silentAfterCancel, liveNote);
    dispatch(effect, effClose);
    std::puts(ok ? "OK" : "FAILED");
    return ok ? 0 : 1;
}
