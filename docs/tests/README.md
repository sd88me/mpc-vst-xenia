# Xenia test results

| Report | Coverage |
| --- | --- |
| [Xenia 1.2.0 candidate qualification](2026-12-05-xenia-1.2.0.md) | SDK and OpenMPC archives, Windows host, ARM64 harness, local OpenMPC upgrade and tests in the MPC application. Includes package and ELF SHA-256 hashes. |
| [Four-instance endurance](2026-12-05-four-instance-endurance.md) | Cold-start and worker placement comparisons, four-track playback and project reopen. |
| [Preset compatibility](2026-12-04-preset-compatibility.md) | Restoring 1.1.1 project state, favourite reload and naming, and MIDI bank selection. |
| [Pad Favourites](2026-12-04-pad-favourites.md) | Pad configuration and early routing checks. The final candidate report records the later physical pad recalls. |
| [Gearmulator 2.2.28 and Xenia 1.1.1](../gearmulator-2.2.28.md) | Engine migration, ARM64 packaging, unload and accelerated Arranger bounce. |
| [CPU benchmark](../cpu-benchmark.md) and [memory benchmark](../memory-benchmark.md) | Comparative measurements for earlier builds and their test conditions. |

The 1.2.0 hardware report covers MPC One Gen 2 on MPC OS 3.10.1.12. All four tracks played after reopening, and the application displayed a Low Memory warning at 88%. The three four-instance starts with zero dropouts and zero missed callbacks were measured with a standalone harness on that device. The native SDK installation was checked in the MPC application. The OpenMPC upgrade was tested locally against a copied configuration.

## Upstream review branch checks

| Case | Environment | Result |
| --- | --- | --- |
| BLD-01 / PAR-02 | Windows VST host with a simulated engine | Pass. VST version 1200, UID XenA, 393 parameters and the disabled Pad Favourites automation flag. The regenerated parameter table matched the committed one, with all 391 original indices preserved. |
| AUD-05 | Windows VST host with a simulated engine and the native cadence test | Pass. Explicit offline stereo rendering at 44.1 and 48 kHz, stop and return to live. |
| PAR-02 | Windows MIDI routing harness | Pass. All 64 slots, paired MIDI note events, playback bypass and disarming. |
| PERF-01 | Windows topology test | Pass. Four fast cores, a constrained host mask and a homogeneous system. |
| UI | Windows skin generator, Pillow 9.5.0 and FreeType 2.13.0 | Pass. All 1,108 PNGs and both TUI and Q-Link definitions match the 1.2.0 candidate byte for byte in both rebuilt archives. A packaging run with Pillow 13.0.0 and FreeType 2.14.3 changed decoded pixels in 698 PNGs. |
| BLD-02 | Zig ARM64 Release build | Pass. The plugin and the engine, bounce, topology, UC/DSP wait and memory test executables built successfully. |
| BLD-02 / BLD-03 | SDK and OpenMPC packaging | Pass. Both rebuilt archives passed the ZIP CRC check and contain the same ARM64 ELF. The SDK validator reported zero errors and the 508 known Q-Link geometry warnings. The OpenMPC catalog validator reported zero warnings. |

| Rebuilt archive | SHA-256 |
| --- | --- |
| SDK ZIP | `f86b6d7276e6546add086b16be502044dc9fba9ed5766d6a3e4155247ad91888` |
| OpenMPC ZIP | `cef8d8b2b8c724c99ae88eb262e73d2f0434b367806017fd3c4e96c97f1d5bf4` |

The rebuilt ELF SHA-256 is `0f9dcebd3c2fda15d13e1c24978186a339832cae5938960ad1e6611bfe64cc3d`. The changed archive entries are the ELF and, in the OpenMPC archive, its generated checksum manifest. All 26 ELF sections allocated at runtime match the device-tested module in contents, address, size, flags and alignment. The section contents that differ are `.debug_info`, `.debug_line`, `.debug_str` and `.symtab`. The debug sections include the path of the review checkout. Hardware observations remain attributed to the candidate hashes in the [qualification report](2026-12-05-xenia-1.2.0.md). The full Linux ASan/UBSan host suite with ROM and a fresh MPC application session were outside this branch verification.

## Reproduce the checks

On Linux, set `MPC_VST` to a checkout of `mpc-vst-plugins`. The scripts default to the vendored SDK 1.1. For tests that boot the emulator, set `XENIA_ROMS` to a directory containing your own Microwave XT or Microwave II firmware.

```sh
XENIA_ROMS="$XENIA_ROMS" MPC_VST="$MPC_VST" bash tests/run.sh
cmake -S . -B build/native-checks -G Ninja -DMPC_VST="$MPC_VST"
cmake --build build/native-checks --target \
  xenia_bounce_mode_test xenia_core_topology_test xenia_uc_dsp_wait_test
build/native-checks/xenia_bounce_mode_test
build/native-checks/xenia_core_topology_test
build/native-checks/xenia_uc_dsp_wait_test
MPC_VST="$MPC_VST" bash build-sdk.sh all
MPC_VST="$MPC_VST" bash tools/package_catalog.sh
```

For MPC application checks, use a test copy of a project with an instrument track, notes at known positions and recorded cutoff automation. On BANKS, enable Pad Favourites with a known populated slot and confirm recall while stopped. Render the source in the Arranger with **Bounce to Audio Track**, mute both source instruments if the project has two, and verify the clip's position, automation and solo playback after reopening. For four-instance checks, record the firmware, sample rate, callback size, dropout counts and any memory warnings. Record the SHA-256 of the package and loaded module with the result.

Raw logs, proprietary firmware, sound banks and private project fixtures mentioned in the historical reports are local campaign inputs and outputs.
