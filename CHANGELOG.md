# Changelog

## Unreleased

[Xenia 1.2.0 candidate test results](docs/tests/README.md)

### Features

- Recall the plugin's favourites from physical pads with the optional Pad Favourites control on BANKS. [Setup and compatibility checks](docs/tests/2026-12-04-pad-favourites.md)
- Add RELOAD for the active favourite or bank preset, rename identical favourites in place, and allow 20-character names. [Preset compatibility checks](docs/tests/2026-12-04-preset-compatibility.md)

### Fixes

- Keep valid startup audio in the ring before the engine signals readiness. Install the XT panel callbacks before starting the microcontroller and synchronize its shutdown with the DSP. [Cold-start checks](docs/tests/2026-12-05-four-instance-endurance.md#cold-start-follow-up)
- Clear a pending MIDI Bank Select when restoring project state. The VST UID and the indices of the 391 existing parameters are preserved. [Preset compatibility checks](docs/tests/2026-12-04-preset-compatibility.md)

### Optimizations

- Reduce the DSP audio rings from 4,096 to 2,048 frames with space reserved for boot input and device latency. Let the XT microcontroller wait for DSP progress after boot.
- Distribute DSP workers across all fast cores allowed by the host and move the selected microcontroller when firmware is ready. [Four-instance measurements](docs/tests/2026-12-05-four-instance-endurance.md#early-placement-and-dedicated-dsp-cores)
- Reduce the size of knob and dial filmstrips by sharing the static pixels across animation frames.

## 1.1.1

### Build and packaging

- Port the native plugin to Akai MPC Plugin SDK 1.1 and record the SDK version and license alongside the vendored files.
- Finalize C++ static objects when unloading the Zig-built plugin on Linux. [Unload validation](docs/gearmulator-2.2.28.md)

### Fixes

- Supply audio to accelerated MPC Arranger bounces on demand when the host confirms offline processing or starts an accelerated render after reconfiguration. [Bounce validation](docs/gearmulator-2.2.28.md#follow-up-on-accelerated-arranger-renders)
- Follow the MPC transport for MIDI clock, including tempo changes, seeks and stops.
- Restore the reference pick-list artwork and inverted selection in Classic and Shadow while reusing the shared tab backgrounds. [Skin comparison](docs/memory-benchmark.md#follow-up-candidate-with-reference-menus)
- Close the shared Xenia log when the last instance is removed. [Log lifetime checks](docs/cpu-benchmark.md#shared-log-lifetime)
- Reset local momentary controls after use and refresh bank and preset readbacks when RANDOM changes the sound. [CPU and control validation](docs/cpu-benchmark.md#follow-up-on-mpc-one-gen-2)
- Keep MIDI Bank Select pending until a valid Program Change, and follow the new sound in the patch and bank pages.
- Save valid JSON for edited sounds and preserve the restored bank when a project loads during a pending bank change.

### Optimizations

- Update the emulation engine to Gearmulator 2.2.28. [Port and validation](docs/gearmulator-2.2.28.md)
- Allocate DSP and JIT memory on demand and poll parameter readbacks when changes are pending.
- Use 4,096-frame DSP audio rings and scale the device latency cap to the ring size. [Memory and package validation](docs/gearmulator-2.2.28.md#cpu-and-memory-optimization-follow-up)
- Distribute DSP and related workers across the fast cores allowed by the host and report DSP CPU for the active instance. [Scheduling validation scope](docs/gearmulator-2.2.28.md#cpu-and-memory-optimization-follow-up)
- Reduce contention between two synth instances on MPC One Gen 2 by moving the MCU that shares the first DSP core and adding 256 frames of live refill headroom. [CPU benchmark](docs/cpu-benchmark.md#move-only-the-mcu-sharing-the-first-dsp-core)
