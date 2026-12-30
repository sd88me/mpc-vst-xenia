#!/usr/bin/env bash
# Real-time check that the plugin does not flood the host with parameter updates (tests/flood_test.cpp). Must print OK.
# Same ROM folders and variables as tests/run.sh.
set -euo pipefail
cd "$(dirname "$0")/.."
SDK="${MPC_SDK:-$HOME/mpc-plugin-builder-sdk}"
[ -f "$SDK/framework/mpc_plugin.h" ] || [ -n "${MPC_SDK:-}" ] || SDK="$HOME/mpc-310-private/mpc-plugin-builder-sdk"   # its older place
MV="${MPC_VST:-$HOME/mpc-vst-plugins}"
ROMS="$(cd "${XENIA_ROMS:-roms}" && pwd)"
python3 tools/gen_sdk_params.py >/dev/null
cmake -S . -B build/x86 -G Ninja -DCMAKE_BUILD_TYPE=Release -DMPC_VST="$MV" >/dev/null
cmake --build build/x86 --target xenia_dsp -j"$(nproc)" > build/engine-x86.log 2>&1 || { grep -E "error" build/engine-x86.log | head -20; exit 1; }
B=build/x86; libs=""
for l in libxenia_dsp.a xtLib/libxtLib.a wLib/libwLib.a hardwareLib/libhardwareLib.a mc68k/lib68kEmu.a synthLib/libsynthLib.a baseLib/libbaseLib.a \
         libresample/libresample.a dsp56kEmu/libdsp56kEmu.a dsp56kBase/libdsp56kBase.a asmjit/libasmjit.a vtuneSdk/libvtuneSdk.a; do libs="$libs $B/$l"; done
T=build/flood; mkdir -p "$T"
S="-O2 -std=c++17 -pthread -w"
N="${XENIA_NAME:-Xenia}"
g++ $S -Wall -Wextra -DXENIA_TEST -DXENIA_NAME="\"$N\"" -I"$SDK/framework" -I"$MV/wrapper" -Isrc -c src/XeniaPlugin.cpp -o "$T/plugin.o"
g++ $S -DXENIA_EXPECT_NAME="\"$N\"" -I"$SDK/framework" -Isrc -c tests/flood_test.cpp -o "$T/host_test.o"
g++ $S -o "$T/xeniatest" "$T/plugin.o" "$T/host_test.o" -Wl,--start-group $libs -Wl,--end-group -ldl -lm
pf="$(mktemp -d)"; trap 'rm -rf "$pf"' EXIT
mkdir -p "$pf/xenia"; cp -r "$ROMS" "$pf/xenia/roms"; cp plugin.json "$pf/"
[ -d "${XENIA_BANKS:-tests/data/banks}" ] && cp -r "${XENIA_BANKS:-tests/data/banks}" "$pf/xenia/banks"
B_="-O2 -std=c++17 -pthread -I$SDK/framework -I$MV/wrapper -Isrc"
g++ $B_ -c src/XeniaPlugin.cpp -o "$T/plugin-fast.o"
g++ $B_ -o "$T/bouncetest" tests/bounce_test.cpp "$T/plugin-fast.o" -Wl,--start-group $libs -Wl,--end-group -ldl -lm
MPC_PLUGIN_FOLDER="$pf" "$T/bouncetest" > "$T/bounce.log" 2>&1 || { grep -E "^(TAKE|LIVE|FAIL)" "$T/bounce.log"; echo "FAILED: bounce_test"; exit 1; }
grep -E "^(TAKE|LIVE|OK)" "$T/bounce.log"
MPC_PLUGIN_FOLDER="$pf" timeout 300 "$T/xeniatest" warm >/dev/null 2>&1 || echo "warm run failed"
MPC_PLUGIN_FOLDER="$pf" timeout 300 "$T/xeniatest" 2>&1 | grep -E "^(==|  |OK|[0-9]+ FAILED)"
