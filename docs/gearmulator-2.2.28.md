# Xenia migration to Gearmulator 2.2.28

Baseline `42e3ffe` includes the Xenia optimizations for Gearmulator 2.2.20, including MPC tempo synchronization. Commit `56fe3fe` updates the engine and carries forward the MPC adaptations. The [vendoring notes](../src/VENDORED.md) list the upstream revisions and retained changes.

The harness uses an MPC One Gen 2 running MPC OS 3.10.1.12 with the XT 2.33 ROM and 128-frame blocks. The AArch64 Release binaries are built with Zig 0.17.1 for Cortex-A55, glibc 2.36 and MPC Plugin SDK 1.1 (`c2a720c`). Linking strips symbols that are unnecessary at runtime.

| Binary | SHA-256 |
| --- | --- |
| Optimized 2.2.20 baseline | `bc414e3f6d06f927133c083cc03f4ef184b12a8b85bdebf2a9fe61ecba0b8ce6` |
| 2.2.28 candidate used for the A/B benchmark | `3a6818d37388d8c4b9624fe37a35a5753cbb85296d28c1b4c0d70d40bab43e16` |
| 2.2.28 candidate with C++ finalization on module unload | `f8a690ca1ec8f117729d7b200489d5eb1f7cf1dbdc527897586a69f6ecd4a79e` |

## A/B benchmark on MPC

CPU usage expresses the combined CPU time of all process threads as a percentage of one core. PSS is measured in the standalone VST harness with no skin loaded. The Dropouts column sums the changes in each instance's dropout counter during the measurement window, after a two-second warmup.

| Scenario | CPU baseline → candidate | PSS baseline → candidate | Dropouts baseline → candidate |
| --- | ---: | ---: | ---: |
| Paused, 2 instances at 44.1 kHz, two 5 s runs | 1.245–1.248% → 1.313–1.315% | 257.93–258.81 → 259.51–259.52 MiB | 0 → 0 |
| Chord, 1 instance at 44.1 kHz, 5 s | 57.90% → 65.63% | 131.55 → 131.96 MiB | 1 → 0 |
| Chord, 2 instances at 48 kHz, 5 s | 119.87% → 123.27% | 258.86 → 259.58 MiB | 53 → 7 |
| Preset changes, 2 instances at 44.1 kHz, 12 s | 92.12% → 112.25% | 258.96 → 259.64 MiB | 2,381 → 1,458 |
| Paused, 4 instances at 48 kHz, 2 s | 2.447% → 2.413% | 512.46 → 513.76 MiB | 0 → 0 |

Playback measurements vary across runs. A separate single-instance diagnostic run measured 64.20% for the baseline and 67.69% for the candidate, with a 29.21 ms onset and zero dropouts on both binaries. Every measured callback completed within the block period during the A/B benchmark. Locked-page counts returned to zero after the instances closed. Confirm playback CPU usage with longer, repeated runs.

## Candidate verification

- `xenia_dsp_memory_test` and `device_test` pass on both versions. They cover aliasing, MMU fallback, mapping failures, JIT and interpreter invalidation, the transport clock and external MIDI fallback.
- `xenia_engine_test` passes on both engines with the XT 2.33 ROM. It covers notes, banks, preset recall and state restoration during startup. The VST harness confirms UID `XenA`, the order of the 391 parameters, the 65 program slots and the ability of each build to read an MPCP chunk from the other build containing synthetic legacy state.
- Both Zig-linked binaries crashed when the process exited after `dlclose`. Those modules registered C++ destructors without a `FINI_ARRAY` entry. The final candidate adds that finalization to the Linux Zig build. The VST cross-compatibility check and two process exits after `dlclose` pass on the MPC. The final three-second runs with one instance at 44.1 kHz and two at 48 kHz produce zero dropouts and onsets of 30.34 and 32.60 ms. PSS after unloading is 3.08 and 9.25 MiB, respectively, with zero locked pages.
- The final package contains this exact ARM64 binary. The SDK validator reports zero errors and the 508 known Q-Link geometry warnings. The regenerated TUI has the same SHA-256 hash as the previous optimized skin (`7a5c08fce7df19e9c3b1ae85129e7024a74821827342654d012fe5e43112ef0d`).

The tests ran in a temporary directory with the existing ROM. Acceptance testing in the MPC application, reopening a real project with automation and testing **Bounce to Audio Track** in the Arranger remain pending.

## CPU and memory optimization follow-up

The reference is the Gearmulator 2.2.28 module with C++ finalization from `5449791`, SHA-256 `f8a690ca1ec8f117729d7b200489d5eb1f7cf1dbdc527897586a69f6ecd4a79e`. Keeping the engine version fixed isolates the CPU and ring changes.

In the preliminary two-instance MPC One Gen 2 run, both DSPs occupied core 4, both audio producers core 5 and both MC68331 workers core 6. Two nine-second runs at 48 kHz used 124.58% of one core with zero dropouts and 85.55% with 2,149 dropouts. The runs delivered different amounts of audio. The preliminary thread-placement experiment ended before the repeats were complete.

The CPU candidate assigns each DSP to the allowed fast core with the fewest Xenia DSPs. It places the instance's audio producer and MC68331 on the available cores and reserves the last fast core for the MPC where the topology allows. The CPU display reads the instance DSP thread clock.

The final CPU candidate moves the MCU sharing the first DSP core after the live ring has refilled and raises the refill target by 256 frames. The loaded-project harness counted zero new dropouts on both instances during three minutes at 48 kHz. [Final CPU measurements](cpu-benchmark.md#move-only-the-mcu-sharing-the-first-dsp-core)

The two ESSI interfaces have one input and one output queue each. At 32,768 frames, the four queues account for about 80.5 MiB of AArch64 ring storage per DSP. At 4,096 frames, the calculated allocation is about 70.4 MiB lower per single-DSP instance. The engine produces 128-frame blocks, the XT splits large requests into chunks of up to 1,024 frames and the internal latency limit is half the ring capacity. The [December 4 ring A/B](memory-benchmark.md#gearmulator-2228-ring-ab-on-mpc-one-gen-2) measured PSS, peak RSS and immediate post-unload PSS.

The Windows ESSI test passed after 64 wraps of each input and output queue, using batched 2,048-frame reads and checking sample order. The December 4 ARM64 Release passed the DSP-memory probe, the transport-clock probe, the cross-version VST state checks and the engine suite with XT ROM 2.33.

The full ARM64 VST suite also passed on December 4. The legacy fixture was a 634-byte project chunk generated on the MPC from the published 0.1.2 module (ELF SHA-256 `ab8983c4bebb7391eb40b765f3fcd8b2e14adf4bbd223c58b7e67f6341e857d2`). The passing run used separate user-bank fixtures based on the audible A001 CS-80 ROM preset. User-bank playback and playback after restoring the edited user sound measured RMS 0.0971 and 0.0649 respectively. The suite also checked paused RANDOM release, state restoration during a pending bank change, invalid chunks and playback at 48 kHz. The host transcript is `build/perf-2.2.28/dec04-host.log`. [Xenia 0.1.2 release](https://github.com/sd88me/mpc-vst-xenia/releases/tag/v0.1.2)

| ARM64 Release build | Module SHA-256 |
| --- | --- |
| Memory only | `546869f89cfef9aa96e045646f5279ae99e39f3e26b83212d776a552901eb20f` |
| Memory and CPU | `3fa21f302bb5a79447d86d2cd54d57082f3a43907e749d80e8fc56e5e9da45ec` |

BLD-02 passed for both Zig AArch64 builds with zero SDK 1.1 errors and 508 known Q-Link geometry warnings. Both modules export `VSTPluginMain`, declare `libc.so.6` and `libm.so.6` dependencies and retain the finalization section. The skin hash matches the previous test campaign.

### December 4 Arranger and automation checks

The One Gen 2 ran MPC OS 3.10.1.12 with the installed Xenia CPU Beta `XenC`, module SHA-256 `adfbd80be850945b7dbd0d0a77b97ea1b3ee3a4882d6140a019ec8cba07b107e`. The project copy `0 0 Xenia Bounce` used four 600-pulse notes at bars 1–4, 120 BPM. Tapping the Arranger ruler moved the playhead from bar 1 to bar 3. After two touchscreen movements in Write mode, the `play_v1` (Filter 1 Cutoff) lane contained 17 automation events. After saving and reopening in Read mode, the Xenia control displayed 0 and then 127 without further edits. The clock probe separately checks MIDI-clock behavior on seeks.

**AUD-05 failed on audio continuity.** Bounce to Audio Track was performed before adding automation. It used Selected Clip, Arrangement and a zero-second tail and produced 352,800 stereo 24-bit PCM frames at 44.1 kHz. The new clip starts at tick zero, uses source frames 0–352,799 and has Warp enabled. The four measured attacks were 51.45, 5.62, 22.86 and 5.26 ms after their scheduled note positions. In the 50–280 ms portion of each held note, the longest simultaneous dips below −90 dBFS were 37.73, 140.86, 130.61 and 101.59 ms. The saved project reopened with both instruments muted and the separate bounced track produced a stereo mixer signal peaking at −31.79 dB. The WAV and captures are in `build/perf-2.2.28/`.

### Follow-up on accelerated Arranger renders

The baseline `XenD` trace (ELF SHA-256 `9eefd10a91c07da0ab5faad1d2639aa9e1c9d33eefff0e351d79bd6a06c9fdc4`) measured 2,757 musical callbacks of 128 frames at 44.1 kHz in 0.399 seconds of wall time. The host reported process level zero and issued stop, reconfiguration and start events. Across the two instances, 5,025 musical callbacks received no engine audio. The WAV captured in the baseline comparison had a 132.52 ms dip within a held note.

The fix uses the explicit VST offline level when available. With process level zero, three consecutive accelerated intervals after a processing restart and block-size reconfiguration confirm offline operation. Offline audio uses bounded demand on the emulator thread, with production limited to the requested engine frames. The live path still drains the ring without waiting for production.

**AUD-05 passed on the 44.1 kHz Arranger fixture with the instrumented fix**, SHA-256 `8a7d8bee355d91477454d36131c67805734bef0c3cc8987ff05fdcc4ecc22a3d`. Both instances delivered every requested frame during the 2,757 musical callbacks. One 128-frame underrun followed the render on the idle second instance. Musical rendering took 4.742 seconds. The corrected eight-second, stereo 24-bit WAV has attacks at 7.85, 7.64, 7.73 and 8.34 ms after the scheduled note positions. The longest dip in the same held-note windows was 0.02 ms. The audio clip starts at tick zero with source frames 0–352,799 and Warp enabled. After saving and reopening, the corrected track played in solo with a −35.90 dB stereo meter reading. The prior bounce and both instrument tracks were silent during the replay. The corrected WAV SHA-256 is `aa26b61f824196ef8ed299844b350332f312c247dcee7274b277317cdcf9aab2`. See `bounce-fixed-trace-summary.log`, `bounce-fixed-wav-summary.log` and `replay-solo-meter.png` under `build/perf-2.2.28/next-campaign/`.

The cadence regression test covers an unarmed burst, an ordinary paced restart, an accelerated restart, a preroll pause and the return to live. It passed natively on Windows. The rebuilt ARM64 VST host suite also passed with XT ROM 2.33, including project state from Xenia 0.1.2 and live playback at 48 kHz. The uninstrumented Release ELF SHA-256 is `fc09dddec66d4dd513b9c5d046ed36ff1e70d86bed930c73cafc6227241b6355`. Its package with the reference-menu skin passed SDK validation with zero errors and the 508 known Q-Link warnings. The host test transcript is `build/perf-2.2.28/followup-host.log`.

### Remaining acceptance coverage

The [December 3 follow-up](cpu-benchmark.md#follow-up-on-mpc-one-gen-2) records the affinity comparison, release probes and the initial application playback and project reopen checks. The [December 4 extended runs](cpu-benchmark.md#december-4-extended-standalone-runs) reproduced dropouts with the CPU Beta project open and recorded zero on one held-note run with the app idle.

[Two warm application cycles](memory-benchmark.md#application-memory-after-repeated-removal) held the same resident memory immediately after unload and after 60 seconds.

| Case | Procedure |
| --- | --- |
| PERF-01 / PERF-02 | The selected affinity change passed the two-instance playback criterion with the reference project loaded and in the MPC application copy. The harness measured higher aggregate CPU time and lower contention on core 4. [Final CPU campaign](cpu-benchmark.md#move-only-the-mcu-sharing-the-first-dsp-core) |
| AUD-05 | The uninstrumented 1.1.1 SDK package passed on the internal 44.1 kHz audio device, including automation, cancellation and replay after reopening. [Final Arranger acceptance](#xenia-111-arranger-acceptance-on-mpc-one-gen-2) |

### Xenia 1.1.1 release candidate

The December 4 preparation used the vendored MPC Plugin SDK 1.1 and the Windows Zig cross-build for `aarch64-linux-gnu.2.36`, tuned for Cortex-A55. Both ZIPs contain the same uninstrumented `XenA` ELF, SHA-256 `3a2b6bf615df20943a99fb96e35f3ed43906bba2b7eedc6a6f46db6c2105736b`. The SDK archive places the module at `xenia-arm64.so` relative to the plugin folder. The OpenMPC archive places it at `xenia.so`.

| Check | Result | Observation |
|---|---|---|
| VST host contract and bounce routing | Pass on Windows with a simulated engine | Vendor version 1101, UID `XenA` and 391 parameters. An explicit offline render delivered both channels at 44.1 and 48 kHz, and stop returned to live routing. |
| Bounce cadence and CPU topology regressions | Pass on Windows | The bounce state machine covered ordinary and accelerated restarts, preroll and stopping. The topology test covered the One Gen 2 layout, a constrained host mask and a homogeneous layout. |
| Full native test suite with XT ROM | Blocked locally | `release.sh 1.1.1` stopped in the host test because the workstation lacked the XT ROM and legacy project chunk. The SDK package step reused the ARM64 cross-build and the standard catalog script built both ZIPs. |
| BLD-02 | Pass for ARM64 | The staged package and extracted SDK ZIP each had zero SDK validation errors and 508 known Q-Link warnings. The ELF exports `VSTPluginMain`, needs `libc.so.6` and `libm.so.6`, and retains its finalization section. |
| BLD-03 | Pass for SDK and OpenMPC | CRC, SHA-256, plugin identity, XML versions, binary, skin files and licenses matched the intended contents. ROM and bank directories contain only placeholders. The OpenMPC catalog validator reported zero warnings. |
| AUD-05 in the MPC application | Pass at 44.1 kHz | The exact SDK package passed a plain render, a render with recorded cutoff automation, an interrupted take, live playback after cancellation, and playback of both rendered tracks after reopening. [Device results](#xenia-111-arranger-acceptance-on-mpc-one-gen-2) |

| Archive | SHA-256 |
|---|---|
| `Xenia-1.1.1-mpc-sdk.zip` | `97d2a4164a944f9a075cc16b20799d6c4f0cee491bffc1beb1fee5d46cd1cde2` |
| `Xenia-1.1.1-mpc-aarch64.zip` | `41e9a08d7d4f33f8ce1305c43038703bee6be4bcb94a2d08a205f181311216b7` |

### Xenia 1.1.1 Arranger acceptance on MPC One Gen 2

On December 4 the MPC ran OS 3.10.1.12 with its internal 44.1 kHz audio device and 128-frame blocks. ACVS mapped `xenia-arm64.so` from the exact 1.1.1 SDK ZIP built at `102a073`, with ELF SHA-256 `3a2b6bf615df20943a99fb96e35f3ed43906bba2b7eedc6a6f46db6c2105736b`. The Arranger rendered Plugin 001 using Selected Clip, Arrangement and a zero-second extra tail. Both four-bar copies use B034 WarmPad, four notes and 120 BPM.

| Case | Result | Observation |
|---|---|---|
| Plain Arranger bounce | Pass | Stereo PCM, 24-bit, 352,800 frames at 44.1 kHz. Attacks followed the scheduled notes by 8.07, 7.91, 7.82 and 7.87 ms. The longest dip below −90 dBFS in the four held-note windows was 0.02 ms. |
| Interrupt and return to live | Pass | Cancel was sent 2.1 seconds into the automated copy's first render. The Arranger returned with the original instrument tracks, and Plugin 001 then showed stereo signal at −42.33 dB in live playback. Its dropout counter was zero after playback. The complete retry created the audio track. |
| Arranger bounce with automation | Pass | Stereo PCM, 24-bit, 352,800 frames at 44.1 kHz. The project retained 17 recorded cutoff events. The last note's RMS was 0.2459380 with the filter open, compared with 0.0003900 on the second note with the filter closed. The longest held-note dip was 0.02 ms and the WAV peak was 0.7211359 full scale. |
| Clip placement and replay | Pass on both copies | Each rendered clip starts at tick zero with source frames 0–352,799 and Warp enabled. After saving and reopening, each bounced track played in solo with the source tracks silent at the mixer. Captured meter readings were −34.01 dB for the plain render and −4.13 dB for the automated render. |
| Arranger bounce at 48 kHz | N/A on the tested audio device | The advanced Audio Device screen shows a fixed 44,100 Hz for Internal audio. The temporary Advanced Audio Settings toggle was restored to its initial setting. |

The plain and automated WAV hashes are `d1896b9be08b6b4a0785bc7b03b451669291af44fa7d2eb430da4d01ad7a0b3a` and `0fcb185c91e6ef50af768ae5eb325b25977a32fae9a73e5dc77a861c8a0fcc68`. Measurements, the loaded-module proof, and screenshots are in `build/release-1.1.1/`. After the run, ACVS restarted and the restored installation's full file-tree fingerprint matched the original `21b47a9cfef86c1d9d97d782b460ca5b31fc5eef4244145cf894b9104decddc7`. The original module SHA-256 was `d84b7d255a6c0a07e432e672dd8149cb2df87cf9a03ce5e73a854e21eef15796` before and after the campaign.
