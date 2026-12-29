#!/usr/bin/env bash
# Offline x86 test under ASan/UBSan (no device): the native front end + the real engine and your ROM, driven by tests/host_test.cpp in
# real time. Must print OK. XENIA_ROMS: a folder with your Microwave XT/II ROM (default ./roms). XENIA_NAME: the build's name (beta tests).
set -euo pipefail
cd "$(dirname "$0")/.."
SDK="${MPC_SDK:-$HOME/mpc-plugin-builder-sdk}"
[ -f "$SDK/framework/mpc_plugin.h" ] || [ -n "${MPC_SDK:-}" ] || SDK="$HOME/mpc-310-private/mpc-plugin-builder-sdk"   # its older place
MV="${MPC_VST:-$HOME/mpc-vst-plugins}"
ROMS="$(cd "${XENIA_ROMS:-roms}" && pwd)"
python3 tools/gen_sdk_params.py >/dev/null
# A project chunk saved by the released 0.1.2 build, made from that build's own code and your ROM (not committed: it holds a ROM sound).
[ -f tests/data/legacy-0.1.2.chunk ] || XENIA_ROMS="$ROMS" tests/make_legacy_chunk.sh >/dev/null 2>&1
# the engine (unsanitised, Release) for x86, in its own build dir: vst/build/engine/ holds the aarch64 archive
cmake -S . -B build/x86 -G Ninja -DCMAKE_BUILD_TYPE=Release -DMPC_VST="$MV" >/dev/null
cmake --build build/x86 --target xenia_dsp -j"$(nproc)" > build/engine-x86.log 2>&1 || { grep -E "error" build/engine-x86.log | head -20; exit 1; }
B=build/x86; libs=""
for l in libxenia_dsp.a xtLib/libxtLib.a wLib/libwLib.a hardwareLib/libhardwareLib.a mc68k/lib68kEmu.a synthLib/libsynthLib.a baseLib/libbaseLib.a \
         libresample/libresample.a dsp56kEmu/libdsp56kEmu.a dsp56kBase/libdsp56kBase.a asmjit/libasmjit.a vtuneSdk/libvtuneSdk.a; do libs="$libs $B/$l"; done
T=build/test; mkdir -p "$T"
S="-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer -O1 -g -std=c++17 -pthread"
N="${XENIA_NAME:-Xenia}"
g++ $S -Wall -Wextra -DXENIA_TEST -DXENIA_NAME="\"$N\"" -I"$SDK/framework" -I"$MV/wrapper" -Isrc -c src/XeniaPlugin.cpp -o "$T/plugin.o"
g++ $S -DXENIA_EXPECT_NAME="\"$N\"" -I"$SDK/framework" -Isrc -c tests/host_test.cpp -o "$T/host_test.o"
g++ $S -o "$T/xeniatest" "$T/plugin.o" "$T/host_test.o" -Wl,--start-group $libs -Wl,--end-group -ldl -lm
pf="$(mktemp -d)"; trap 'rm -rf "$pf"' EXIT
mkdir -p "$pf/xenia"; cp -r "$ROMS" "$pf/xenia/roms"; cp plugin.json "$pf/"
# user banks (XT single dumps in .syx / .mid), not committed: XENIA_BANKS (default tests/data/banks)
[ -d "${XENIA_BANKS:-tests/data/banks}" ] && cp -r "${XENIA_BANKS:-tests/data/banks}" "$pf/xenia/banks"
# bounce / export: the same notes live, offline (level 4) and as an accelerated bounce (level 0) must start at the same places.
# Built without the sanitisers: it times the calls.
B_="-O2 -std=c++17 -pthread -I$SDK/framework -I$MV/wrapper -Isrc"
g++ $B_ -c src/XeniaPlugin.cpp -o "$T/plugin-fast.o"
g++ $B_ -o "$T/bouncetest" tests/bounce_test.cpp "$T/plugin-fast.o" -Wl,--start-group $libs -Wl,--end-group -ldl -lm
MPC_PLUGIN_FOLDER="$pf" "$T/bouncetest" > "$T/bounce.log" 2>&1 || { grep -E "^(TAKE|LIVE|FAIL)" "$T/bounce.log"; echo "FAILED: bounce_test"; exit 1; }
grep -E "^(TAKE|LIVE|OK)" "$T/bounce.log"
set +e
MPC_PLUGIN_FOLDER="$pf" ASAN_OPTIONS=detect_leaks=1 "$T/xeniatest" tests/data/legacy-0.1.2.chunk > "$T/log.txt" 2>&1
st=$?
grep -E '^(== |  ok   |  FAIL |OK$|FAILED|[A-DUW]: opened|    \(|    [A-Za-z0-9_]+ host )|ERROR: |runtime error' "$T/log.txt" | tail -${TAIL:-120}
exit $st
