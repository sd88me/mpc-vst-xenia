# Xenia 1.1.1

Xenia now uses Gearmulator 2.2.28. This release improves two-instance playback on the MPC One Gen 2, reduces DSP buffer memory and fixes interrupted audio in accelerated Arranger bounces.

## Changes

- The updated worker placement and live buffer reserve produced zero new dropouts on both instances during three minutes of playback in the test project. The busiest fast core had more headroom. The harness used more CPU time overall and the live queue can hold up to 5.80 ms of additional audio. [CPU measurements](../docs/cpu-benchmark.md#move-only-the-mcu-sharing-the-first-dsp-core)
- Smaller DSP rings lowered resident memory by about 70 MiB per single-DSP instance in the measured ARM64 comparison. The Classic and Shadow menus retain their original selection artwork, and the compared skin used about 19 MiB less filmstrip cache in the tested pass. [Memory and skin measurements](../docs/memory-benchmark.md)
- The engine supplies audio on demand for accelerated **Bounce to Audio Track** renders. The final SDK package passed the 44.1 kHz Arranger test on MPC One Gen 2, including cutoff automation, recovery after cancellation and playback of the rendered tracks after reopening. [Arranger validation](../docs/gearmulator-2.2.28.md#xenia-111-arranger-acceptance-on-mpc-one-gen-2)
- Preset, bank and momentary controls update consistently. Edited project sounds save valid state, and the shared engine log closes when the last instance is removed. [Changelog](../CHANGELOG.md)

## Install

- **MPC SDK** (`Xenia-1.1.1-mpc-sdk.zip`) uses the `VST2 Plugins` folder on MPC OS 3.10.1 or later with External Plugin Support enabled.
- **OpenMPC** (`Xenia-1.1.1-mpc-aarch64.zip`) uses the OpenMPC Plugin Manager or the archive's `install.sh` for existing `MPC.settings` installations.

Use the archive that matches your current installation on a 64-bit MPC. Provide your own Microwave II or XT ROM. [Installation and user data](../README.md#install)
