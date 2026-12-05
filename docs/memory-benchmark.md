# Xenia RAM usage on MPC

Testing took place on December 1, 2026. Xenia targets AArch64 Gen 2 MPCs (`file64`) with SDK 1.1 at revision `c2a720c`. The source baseline is `4b527f7`. The A/B binaries are Release builds compiled with Zig for Cortex-A55 and glibc 2.36.

| Local measurement | Baseline | Candidate |
|---|---:|---:|
| DSP fallback buffer permanently allocated with a working MMU | 33 MiB per instance | 0 |
| Interpreter opcode cache on the ARM64 JIT path | 6 MiB per instance | 0 while the interpreter is unused |
| Initial pointer reservation for the JIT block pool | 512 KiB per instance | Grows on demand |
| PNGs referenced by the skin | 1,570 | 796 |
| RGBA surfaces for referenced PNGs, one copy per file | 192.1 MiB | 157.5 MiB |

The first three rows describe allocation sizes. The fallback buffer remains available if MMU setup fails. The 192 MiB virtual DSP window models the three X, Y and P spaces. The engine reserves it with no access permissions before mapping and releases it in full. The overflow views alias a 4 MiB physical block that may stay out of RAM until first access. The estimated 34.7 MiB graphics saving assumes four bytes per pixel. PSS, locked pages and the actual host cache still need measurement.

### Artifacts and checks

| SHA-256 | Baseline | Candidate |
|---|---|---|
| ARM64 ELF | `87c704164aaf9c89ecff60dd716d9d6802664996b7ad1a70641699bdeb57f9a0` | `e739282bc23c78f2bdee9a514e957ff33bcce80e145767cfbe84a35fec2fd6a8` |
| TUI.json | `933d339db9b345edf29ecd9765cd47c2ed36d8591313677708fd06b536a0bef2` | `0415c278179341bff40a2e8a7df93e8008811893a525ca09e382853bb9ca76e6` |

Both TUI files match after replacing PNG references with the SHA-256 hash of each file's contents. The comparison preserves duplicate JSON keys. The Q-Link files are byte-for-byte identical. The ELF64 AArch64 module exports `VSTPluginMain` and declares dependencies on `libc.so.6` and `libm.so.6`.

| Check | Result |
|---|---|
| BLD-02 · ARM64 Release | Passed. The SDK validator reported zero errors and the same 508 warnings for the baseline and candidate. |
| LIF-01/LIF-02 · Linux probe | The ARM64 executable built successfully. Running it was blocked on the Windows workstation, which had no WSL distribution. |
| AUD-01/AUD-03 · engine with ROM | The ARM64 executable built successfully. Testing was blocked by the lack of a local XT ROM and accessible ARM64 runtime. |
| LIF-01/LIF-02 · cache and RAM in MPC | Blocked. The SSH connection attempt to the documented Live III timed out. No hardware measurements were collected for the candidate. |

### Running checks on Linux and MPC

The `xenia_dsp_memory_test` runs on Linux without a ROM. It covers backing store creation failure, partial mapping, fallback without MMU, three cycles of four DSPs, X/Y/P aliases, overflow pages and instruction invalidation in the JIT followed by the interpreter.

```sh
cmake --build <build-linux> --target xenia_dsp_memory_test
<build-linux>/xenia_dsp_memory_test
```

Start hardware testing on the Live III with the firmware actually installed, then use a 4 GB Gen 2 MPC if available. Use the same storage, ROM, banks and project for each comparison. Record the sample rate, block size and hashes of the files actually loaded.

1. Use the baseline skin and compare both binaries. Starting cold, record the empty state, first-load peak and steady state during playback. Repeat with 2 and 4 instances, then with 8 if the load allows. Return to zero instances and measure immediately and again after 60 seconds. Repeat three warm cycles and open a project with multiple instances.
2. Keep the binary fixed when comparing skins. Record the cache before opening the UI, on PLAY, after visiting every tab and menu, and after closing it. Check buttons, Q-Links, lists and theme switching.
3. Record `MemAvailable`, `Shmem` and `Mlocked` in `/proc/meminfo`, then RSS, PSS, Locked and hugetlb in `/proc/<pid>/smaps_rollup`. Record the size of `/var/volatile/tmp/filmstrips` if present, plus DSP and plugin mappings, threads and file descriptors. Use a control instrument if memory is still retained after unloading the plugin.
4. Test playback, chords, sound changes and automation, reload a project and remove one instance while another plays. Repeat during startup and sound changes. Test bouncing to an audio track if the project workflow calls for it.

Verify the A/B criteria on hardware. Peak usage and per-instance overhead should decrease by more than the run-to-run variation. DSP resources should be released after removing the last instance. Available memory should stay above the minimum observed with the baseline under the same load. Startup time and dropouts should stay within the range measured on the baseline with the same project.

### Reducing graphics surface memory

The baseline for this comparison is the deduplicated skin (796 PNGs). All comparison packages use the same candidate ARM64 ELF, SHA-256 `e739282bc23c78f2bdee9a514e957ff33bcce80e145767cfbe84a35fec2fd6a8`.

| Unique RGBA surfaces | Deduplicated baseline | Rotating knob | 24-frame knob |
|---|---:|---:|---:|
| Tab backgrounds | 61.33 MiB | 35.69 MiB | 35.69 MiB |
| Large PLAY knob | 28.13 MiB | 0.66 MiB | 10.55 MiB |
| Other knobs | 14.33 MiB | 4.68 MiB | 4.68 MiB |
| Selection menus | 43.00 MiB | 0.29 MiB | 0.29 MiB |
| Other images | 10.69 MiB | 10.69 MiB | 10.69 MiB |
| **Total** | **157.47 MiB** | **52.01 MiB** | **61.90 MiB** |
| Referenced PNGs | 796 | 461 | 460 |

In the two experimental variants, the large knob used `RotatingImage` or 24 frames, and the other knobs used 33 frames. Tabs reuse one chassis per theme and overlay cutouts from the original artwork. PLAY keeps its own background. Menus reuse border images by size, draw solid fills natively and place labels below the buttons. A dark line and dot mark the active option.

**BLD-02 and UI-01 passed locally.** The SDK 1.1 validator at revision `c2a720c` reports zero errors and the same 508 Q-Link geometry warnings for both variants and the baseline. All 28 recomposed tab backgrounds, including subtabs and both themes, match the baseline pixel for pixel. The Q-Link files are byte-for-byte identical. All 636 selection buttons retain their IDs, mappings and touch rectangles. The referenced PNGs decode successfully and both archives were read in full.

| TUI.json SHA-256 | Value |
|---|---|
| Deduplicated baseline | `0415c278179341bff40a2e8a7df93e8008811893a525ca09e382853bb9ca76e6` |
| Rotating knob | `2550a7b60253328ea7448739002a35d4af14680a812fa5c2d374fac8fb12522c` |
| 24-frame knob | `88883c217b26a07084c7c1f57d64d589c378eed7119a2bed4f31a09e4d0dd316` |

These initial three skins were packaged for an isolated beta (`XenG`) with the same ARM64 ELF, SHA-256 `ea82a7677a64ea50bbaefcb51d12aae2dc6fd6cde7fe42aa28ef634ce3ca50fa`. The [December 4 application comparison](#december-4-graphics-comparison-in-the-mpc-application) used the deduplicated reference and the later candidate with original animations.

Calculations assume one RGBA copy per unique PNG. Record host counters and cache usage with the same project, ELF and theme. Measure cold before loading, when opening PLAY, after visiting the tabs and menus, and after closing the UI. Check pointer travel, touch at the centers and edges of options, menu dismissal, both themes and the physical Q-Links.

### Optimized skin with original animations

The generator produces the optimized skin with the seven original filmstrips, with 101 frames for the knobs and 64 for the PLAY knob. The shared chassis and optimized menus come from the 24-frame variant. The 460 referenced PNGs account for **89.12 MiB of RGBA surfaces**, down from 157.47 MiB for the deduplicated baseline, a saving of **68.35 MiB**.

**BLD-02 and UI-01 passed locally.** The seven filmstrips and 28 recomposed backgrounds match the baseline pixel for pixel. All 50 menu definitions match those of the previous optimized skin. The Q-Link files are byte-for-byte identical. The SDK 1.1 validator reports zero errors and the 508 existing warnings. The archive was read in full.

The local package uses the ARM64 binary from the earlier CPU tests (`436c5106d6dbfb2feda40ab8e2fec006d0715cbd2713cdb01648e275ae60b8c5`). Its `TUI.json` SHA-256 is `7a5c08fce7df19e9c3b1ae85129e7024a74821827342654d012fe5e43112ef0d`. The same skin was used with the December 4 beta.

## Gearmulator 2.2.28 ring A/B on MPC One Gen 2

On December 4, 2026, the standalone VST harness compared the `5449791` module with 32,768-frame ESSI rings (SHA-256 `f8a690ca1ec8f117729d7b200489d5eb1f7cf1dbdc527897586a69f6ecd4a79e`) against the memory-only candidate with 4,096-frame rings (SHA-256 `546869f89cfef9aa96e045646f5279ae99e39f3e26b83212d776a552901eb20f`). Both builds used Gearmulator 2.2.28, XT ROM 2.33, firmware 3.10.1.12, 128-frame callbacks, a two-second warm-up and two runs per build in ABBA order. No skin was loaded. The reported peak RSS is the process high-water mark through the measured interval, including startup.

| Workload | Running PSS, reference → compact | Peak RSS, reference → compact | PSS after module unload, reference → compact |
|---|---:|---:|---:|
| 1 held, 44.1 kHz, 6 s | 132.10 → 61.66 MiB | 208.20–208.31 → 137.72–137.83 MiB | 3.20–3.21 → 3.20 MiB |
| 2 held, 48 kHz, 8 s | 259.72–259.73 → 118.85 MiB | 410.80–411.02 → 269.91–270.05 MiB | 8.91–9.41 → 9.15–9.41 MiB |
| 4 paused, 48 kHz, 5 s | 513.94–514.84 → 232.17–233.10 MiB | 813.10–816.24 → 531.43–534.42 MiB | 20.91–21.65 → 21.12–21.17 MiB |

Mean PSS fell by 70.45 MiB with one instance, 140.87 MiB with two and 281.76 MiB with four. Locked pages returned to zero after each unload. Time to readiness with four paused instances was 3.87–4.05 s with the reference and 2.18–3.18 s with compact rings. The one-instance trials had zero new dropouts. The two-instance trials, which used the old affinity policy on both sides, had 770–830 new dropouts with the reference and 795–856 with the candidate. No measured callback exceeded its block period. Full traces are in `build/perf-2.2.28/dec04-ram.log`.

A follow-up with two paused instances at 48 kHz measured 9,021 KiB PSS immediately after unloading the reference and 9,533 KiB after unloading the compact build. The readings were identical 60 seconds later. Locked pages returned to zero in both runs. These are standalone harness measurements. The trace is in `build/perf-2.2.28/dec04-post.log`.

## December 4 graphics comparison in the MPC application

The One Gen 2 ran MPC OS 3.10.1.12 with two instances in the same project copy. Both skins used the same isolated `XenG` ELF, SHA-256 `6fc6f7e4308d6b956953a357484f6f4644fc12e75f092decfd947792cffee6b8`. The reference TUI was `0415c278179341bff40a2e8a7df93e8008811893a525ca09e382853bb9ca76e6`. The candidate with original animation filmstrips was `7a5c08fce7df19e9c3b1ae85129e7024a74821827342654d012fe5e43112ef0d`.

| MPC checkpoint | Reference PSS | Candidate PSS | Reference cache | Candidate cache |
|---|---:|---:|---:|---:|
| At project selection after restart | 376,085 KiB | 376,085 KiB | 1,543,072 KiB | 1,884,664 KiB |
| Project loaded | 482,704 KiB | 528,028 KiB | 1,674,260 KiB | 1,973,908 KiB |
| After the skin exercise | 486,852 KiB | 529,820 KiB | 1,674,260 KiB | 1,973,908 KiB |
| Skin closed | 484,496 KiB | 529,820 KiB | 1,674,260 KiB | 1,973,908 KiB |

The filmstrip cache grew by 128.11 MiB during the reference pass and 87.15 MiB in the candidate pass. The cache persisted across application restarts and the passes started with different cache contents. The observed difference of 40.96 MiB describes the additions in these two passes. The candidate's application PSS was about 42 MiB higher after the exercise.

**UI-02 visual parity failed.** The captured PLAY page before and after the cutoff drag, the FILTER page and Shadow PLAY matched pixel for pixel in the tested regions after masking the live DSP counter. The effects menu differed at 17,124 of 171,765 pixels (9.97%) in both themes. The selected Off entry changed from inverse fill to an outline and dot, and differences extended to the menu perimeter. A drag reached cutoff 0, the effects menu opened and the centre and edge taps closed it in both builds. Physical Q-Link input had already been verified with the CPU Beta. The graphics comparison checked the visible Q-Link highlight. The full-animation candidate was rejected on visual parity. The reduced-frame and rotating prototypes were left staged for experiments. Paired captures and counters are in `build/perf-2.2.28/graphics-*` and `build/perf-2.2.28/mpc-graphics-*`.

### Follow-up candidate with reference menus

The generator restores the reference pick-list frame, baked captions and inverse-fill selection in both themes. It retains the shared chassis, cropped tab artwork, image deduplication and all seven original filmstrips. The local comparison verified 50 menu definitions and their decoded images, 28 recomposed page backgrounds, the other control definitions and byte-identical Q-Link maps. The generated `TUI.json` SHA-256 is `ab19591ea6540f62e41cc4c02bd89fb1b70c63deebec08fe1fb5788b2ae6b260`. One RGBA copy per unique referenced PNG accounts for 131.83 MiB, down 25.64 MiB from the deduplicated reference estimate of 157.47 MiB. The SDK 1.1 validator reported zero errors and 508 known warnings on the isolated beta package.

The physical comparison used the same `XenG` binary (`ea82a7677a64ea50bbaefcb51d12aae2dc6fd6cde7fe42aa28ef634ce3ca50fa`) for both passes. ACVS rebuilt a fresh 210,404 KiB filmstrip cache to project selection in each pass. The same two-instance project, cutoff drag, menu centre and edge taps, FILTER visit and theme switch followed. The sampled PLAY, FILTER and Shadow regions matched, with the live DSP text masked on the PLAY pages. Both 495 × 347 effects menu regions matched pixel for pixel. Cache use after the exercise was 341,592 KiB with the reference and 322,576 KiB with the candidate, a reduction of 18.57 MiB. App PSS was 804,046 and 812,210 KiB respectively, a difference of +7.97 MiB. Starting PSS also differed (462,647 versus 440,115 KiB). The cache reduction was observed for this pass. A process PSS saving has yet to be demonstrated. Captures and raw counters are in `build/perf-2.2.28/next-campaign/`.

### Application memory after repeated removal

Two warm cycles used the installed `XenC` CPU Beta (`adfbd80be850945b7dbd0d0a77b97ea1b3ee3a4882d6140a019ec8cba07b107e`) in a saved two-instance copy. Both plugin tracks were deleted from the working project, and the original copy was reopened to start the second cycle. ACVS stayed on PID 11672.

| Cycle | PSS with two instances | Immediately after removal | After 60 seconds | Private hugetlb after removal |
|---|---:|---:|---:|---:|
| 1 | 665,722 KiB | 559,970 KiB | 559,970 KiB | 368,640 KiB |
| 2 | 645,082 KiB | 559,970 KiB | 559,970 KiB | 368,640 KiB |

Both zero-instance snapshots had no Xenia module mappings, DSP A threads or MC68331 threads. The filmstrip cache returned to 223,320 KiB and ACVS Locked returned to 555,958 KiB in both cycles. The shared log descriptor count moved from two to one in both cases. One descriptor was already retained by the earlier graphics pass. The application still held the same host PSS and huge pages across these two warm cycles. Raw counters are in `build/perf-2.2.28/next-campaign/sample-ram-*`.
