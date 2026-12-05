#!/usr/bin/env bash
# Build the ARM64 MPC Plugin SDK package, a side-by-side beta, or run local host tests.
set -euo pipefail
cd "$(dirname "$0")"
source scripts/sdk-env.sh

mode="${1:-all}"
name=Xenia; uid=XenA; slug=xenia
if [ "$mode" = beta ]; then name="Xenia 2 Beta"; uid=XenB; slug=xenia2beta; fi
folder="build/sdk/sd88me - VST - $name"

case "$mode" in
  all|beta|test)
    MV="${MPC_VST:-$HOME/mpc-vst-plugins}"
    [ -f "$MV/wrapper/engine.h" ] || { echo "Missing $MV/wrapper/engine.h (set MPC_VST)" >&2; exit 1; }
    MV="$(cd -- "$MV" && pwd)"
    python3 tools/gen_sdk_params.py
    ;;
  package)
    [ "$#" -eq 2 ] && [ -f "$2" ] || { echo "usage: $0 package <ARM64 shared library>" >&2; exit 1; }
    ;;
  *) echo "usage: $0 [all|beta|test|package <ARM64 shared library>]" >&2; exit 1 ;;
esac

if [ "$mode" = test ]; then
  MPC_SDK="$SDK" MPC_VST="$MV" tests/run.sh
  native=build/sdk-native
  cmake -S . -B "$native" -G Ninja -DCMAKE_BUILD_TYPE=Release -DMPC_SDK="$SDK" -DMPC_VST="$MV"
  cmake --build "$native" --target xenia_sdk --parallel "$(nproc)"
  g++ -std=c++17 -O2 -I"$SDK/framework" -o "$native/host_sim" "$SDK/tools/host-sim/host_sim.cpp" -ldl -lpthread -lm
  scratch="$(mktemp -d)"; trap 'rm -rf "$scratch"' EXIT
  mkdir -p "$scratch/xenia"
  cp -r "${XENIA_ROMS:-roms}" "$scratch/xenia/roms"
  cp plugin.json "$scratch/"
  export MPC_PLUGIN_FOLDER="$scratch"
  "$native/host_sim" "$native/xenia.so" dump > "$native/dump.log"
  python3 - "$native" <<'PY'
import json
import sys
from pathlib import Path

native = Path(sys.argv[1])
text = (native / "dump.log").read_text(errors="replace")
decoder = json.JSONDecoder()
for index, char in enumerate(text):
    if char != "{":
        continue
    try:
        entry, _ = decoder.raw_decode(text[index:])
    except ValueError:
        continue
    if isinstance(entry, dict) and "params" in entry:
        (native / "params.json").write_text(json.dumps(entry, indent=2) + "\n", encoding="utf-8")
        break
else:
    sys.exit("host_sim dump: parameter JSON not found")
PY
  "$native/host_sim" "$native/xenia.so" test --notes 60,64,67 --wav "$native/test.wav" > "$native/test.log" 2>&1 || {
    tail -40 "$native/test.log" >&2
    exit 1
  }
  tail -20 "$native/test.log"
  exit 0
fi

if [ "$mode" = package ]; then
  binary="$2"
else
  image=xenia-a64-builder
  docker image inspect "$image" >/dev/null 2>&1 || docker build -q -t "$image" -f scripts/Dockerfile scripts
  target="build/sdk-a64/$slug"
  docker run --rm -u "$(id -u):$(id -g)" -v "$PWD":/b -v "$SDK":/sdk:ro -v "$MV":/mv:ro -w /b "$image" bash -euc '
    cmake -S . -B "$1" -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/aarch64-toolchain.cmake \
      -DCMAKE_BUILD_TYPE=Release -DMPC_SDK=/sdk -DMPC_VST=/mv "-DXENIA_NAME=$2" "-DXENIA_UID=$3"
    cmake --build "$1" --target xenia_sdk --parallel "$(nproc)"
  ' bash "$target" "$name" "$uid"
  binary="$target/xenia.so"
fi

mkdir -p build/sdk
stage="$(mktemp -d build/sdk/.xenia.XXXXXXXX)"
trap 'rm -rf "$stage"' EXIT
staged="$stage/${folder##*/}"
mkdir -p "$staged/VST" "$staged/xenia/roms" "$staged/xenia/banks"
cp "$binary" "$staged/VST/$slug-arm64.so"
python3 - "$name" "$slug" "$uid" "$staged" <<'PY'
import json
import sys
from pathlib import Path

name, slug, uid, folder = sys.argv[1:]
folder = Path(folder)
manifest = json.loads(Path("plugin.json").read_text(encoding="utf-8"))
manifest.update(name=name, uid=uid, file64=f"VST/{slug}-arm64.so")
(folder / "plugin.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
(folder / "version.xml").write_text(
    '<?xml version="1.0" encoding="utf-8"?>\n'
    '<plugincontent version="1.0">\n'
    f'    <version>{manifest["version"]}.0</version>\n'
    '    <uiversion>0.1.0.0</uiversion>\n'
    '</plugincontent>\n', encoding="utf-8")
PY
cp release/xenia/roms/PUT_XT_ROM_HERE.txt "$staged/xenia/roms/"
cp release/xenia/banks/PUT_SYSEX_BANKS_HERE.txt "$staged/xenia/banks/"
cp LICENSE CREDITS.md "$staged/"
cp "$SDK/LICENSE" "$staged/MPC-Plugin-SDK-LICENSE.txt"
if [ "$mode" = beta ]; then
  # Only the local beta can carry private ROMs and banks.
  for rom in "${XENIA_ROMS:-roms}"/*; do
    case "$rom" in *Zone.Identifier) continue ;; esac
    if [ -f "$rom" ]; then cp "$rom" "$staged/xenia/roms/"; fi
  done
  banks="${XENIA_BANKS:-tests/data/banks}"
  if [ -d "$banks" ]; then cp -r "$banks"/. "$staged/xenia/banks/"; fi
fi
XENIA_SKIN_OUT="$staged/Plugin Skins" python3 tools/make_tui.py
validation=()
if [ "$mode" = all ] && [ -f build/sdk-native/params.json ]; then
  validation=(--params build/sdk-native/params.json)
fi
python3 tools/validate_sdk.py "$SDK" "$staged" "${validation[@]}"
rm -rf "$folder"
mv "$staged" "$folder"
echo "built: $folder"
