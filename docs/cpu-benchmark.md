# Xenia CPU usage on MPC

The optimization targets the parameter synchronization worker. It keeps its 10 ms interval for the current program and host notifications. It scans parameters only when an action needs to be released, a value needs to be read back or the engine reports a revision. When a control gesture defers a readback, the worker signals that work remains. Text, the shared skin and display notifications keep their existing update rates.

## Release comparison

The baseline is `4b527f7` with the local DSP memory and skin changes already present at the start of testing. The candidate differs only in `src/XeniaPlugin.cpp`. Both binaries are ARM64 builds compiled with Zig for Cortex-A55, glibc 2.36 and MPC Plugin SDK 1.1 (`c2a720c`).

| ELF | SHA-256 |
|---|---|
| Baseline | `e739282bc23c78f2bdee9a514e957ff33bcce80e145767cfbe84a35fec2fd6a8` |
| Candidate | `436c5106d6dbfb2feda40ab8e2fec006d0715cbd2713cdb01648e275ae60b8c5` |

| Case | Local verification |
|---|---|
| BLD-02 | Passed with `tools/validate_sdk.py`. Zero errors and 508 existing Q-Link geometry warnings on the same skin. The generic SDK validator also flags the missing `file32` entry. Xenia declares ARM64 only. |
| PAR-02 / LIF-01, partial | Windows host with a simulated engine. Eight PRESET + repetitions on two instances without audio callbacks, followed by one repetition on the remaining instance after closing the other. |
| STA-02 / STA-03, partial | VST contract, synthetic legacy state restoration, MPCP save, rejection of a truncated chunk and state after closing another instance. |
| PERF-01 | Four simulated engine instances on Windows with callbacks stopped. After a 2 s warmup, two 10 s measurements per build in alternating order yielded 0.31 to 0.62% of one core for each version. |

## Comparison on MPC One Gen 2

The standalone VST harness used firmware 3.10.1.12 and the XT 2.33 ROM already on the MPC. It loaded the binaries from a temporary directory. The allowed core mask was 0–7. The frequency policies exposed a maximum of 1.8 GHz for cores 0–3 and 2.4 GHz for cores 4–7.

Measurement starts after a 2 s warmup with the DSP clock at 100%. CPU usage expresses the harness process's CPU time across all threads as a percentage of one core's capacity. The p99 and maximum measure a single instance's `processReplacing` call. With 128-frame blocks, the block period is 2.90 ms at 44.1 kHz and 2.67 ms at 48 kHz. Dropouts come from the engine counter read at the beginning and end of each window. Onset is measured from the MIDI event offset at the middle of the block to the first sample in either channel whose amplitude exceeds 0.0001.

| Workload | CPU baseline → candidate | P99 / max baseline → candidate | Dropouts |
|---|---:|---:|---:|
| 2 paused instances, 2 × 8 s per build | 1.805 / 1.796% → 1.452 / 1.440% | Callbacks stopped | 0 in both builds |
| 1 instance, callbacks without MIDI, 5 s at 44.1 kHz | 66.40% → 63.17% | 3.50 / 10.21 µs → 3.21 / 11.08 µs | 0 → 0 |
| 1 instance, held chord, 7 s at 44.1 kHz | 68.35% → 64.07% | 2.92 / 23.92 µs → 3.21 / 46.08 µs | 0 → 0 |
| 2 instances, held chord, 7 s at 48 kHz | 124.77% → 124.41% | 7.00 / 59.50 µs → 7.88 / 59.50 µs | 0 → 0 |
| 2 instances, preset changes, 20 s at 44.1 kHz | 127.36% → 128.47% | 3.50 / 35.58 µs → 3.50 / 44.33 µs | 0 → 0 |
| 2 instances, preset changes, 45 s at 44.1 kHz, reversed order | 125.26% → 127.37% | 4.08 / 45.21 µs → 3.79 / 36.17 µs | 0 → 0 |

While paused, the harness process uses 19.7% less CPU on average, a reduction of 0.35 percentage points of one core's capacity. Silent playback and each held-chord workload were measured once per build. For the held chord, stereo RMS changes from 0.1441 to 0.1458 at 44.1 kHz and from 0.1384 to 0.1392 at 48 kHz. First onset changes from 30.07 to 30.16 ms at 44.1 kHz and from 31.60 to 32.54 ms at 48 kHz. Two instances reached readiness in 0.75 to 0.87 s on the baseline and 0.79 to 0.89 s on the candidate.

The two preset-change runs show an increase of 1.11 to 2.11 percentage points in total CPU usage. In the 45 s run, RMS changes from 0.0867 to 0.0879. The number of samples above full scale drops from 77 to 4. All samples were finite and all calls completed within the block period. The measurements show lower CPU usage while paused. Attributing the difference under load would require per-thread measurements and more repetitions.

Both builds still have detailed engine startup tracing enabled. Time to readiness includes that tracing. The `mpc-short.log`, `mpc-live.log` and `mpc-soak.log` captures and the harness are in `build/cpu-optimization/`.

The PERF-01 and PERF-02 measurements above cover the standalone harness. The application validation is recorded in the follow-up below.

## Follow-up on MPC One Gen 2

Test date 2026-12-03. MPC OS 3.10.1.12 with XT ROM 2.33.

The original parameter-worker A/B uses the same historical binaries listed above. A second pair compares Gearmulator 2.2.28 with the 4,096-frame DSP rings alone against the same engine and rings with the worker placement change in `f8f6b25`. See the [migration report](gearmulator-2.2.28.md#cpu-and-memory-optimization-follow-up) for those binary hashes.

Code review found that local momentary controls set the per-parameter release flag without marking the worker's pending scan. RANDOM could also leave a bank or preset readback pending. Both paths now signal the worker. The Windows VST test with a simulated engine reproduced the local release failure on `c4eeef6` and passed with the fix, including repeated PRESET +, RANDOM and + FAV calls across two paused instances and another call after one instance was closed.

The ROM-based host suite now waits for the worker's RANDOM release notification before sending audio or forcing a test tick. Its test source compiled locally. The focused Windows regression ran with the simulated engine.

The isolated app build is **Xenia CPU Beta**, VST UID `XenC`, with SHA-256 `aa2049f79d798e0d34c860834e32f6e10a891df4b293af860428fbed20b754fc`. It includes the local momentary fix on top of `c4eeef6` and uses the existing optimized skin, SHA-256 `7a5c08fce7df19e9c3b1ae85129e7024a74821827342654d012fe5e43112ef0d`. BLD-02 passed with zero validation errors and the 508 known Q-Link geometry warnings.

The standalone harness sampled Linux thread CPU clocks at the measurement boundaries. Threads were grouped by name and allowed core mask. The historical two-instance preset runs used 44.1 kHz, 128 frames, 2 s of warmup and 10 s of measurement in ABBA order. Combined interface worker CPU went from 1.66–1.71% to 1.29–1.31% of one core. Process CPU varied from 122.63–142.90% on the baseline and 112.88–123.55% on the candidate as DSP, MC68331 and producer loads varied. The baseline recorded 0 and 169 new dropouts, and the candidate recorded 333 and 830. Lower worker CPU is reproducible in these runs. The audio throughput differed and a total CPU gain under preset load is unverified.

| Gearmulator 2.2.28 with smaller rings, before → after worker placement | Process CPU | DSP CPU, thread clocks | Maximum callback |
|---|---:|---:|---:|
| 2 held instances, 48 kHz, 2 × 8 s per build | 122.61–123.58% → 121.15–122.44% | 57.39–58.63% → 54.13–54.79% | 58.92 µs → 145.54 µs |
| 2 instances changing presets, 44.1 kHz, 2 × 10 s per build | 124.01–124.90% → 121.45–123.66% | 58.22–58.31% → 53.84–55.36% | 32.67 µs → 143.50 µs |
| 4 paused instances, 48 kHz, 1 × 5 s per build | 2.91% → 1.19% | 0% → 0% | Callbacks stopped |

Both current builds produced zero new dropouts and zero late callbacks. The placement candidate distributed the two DSPs across cores 4 and 5, while the reference used core 4 for both. The worst callback increased to 146 µs and remained within the 2.67 ms period at 48 kHz. With two instances, PSS stayed near 119 MiB for both compact-ring builds. With four paused instances, it was 233.0 MiB before placement and 232.2 MiB after. Locked pages returned to zero after closing all instances. The ARM64 DSP-memory and device probes passed. Raw timings, onset, levels and per-thread data are in `build/cpu-optimization/follow-up-mpc.log`.

| MPC application case | Result |
|---|---|
| BLD-02 / UI-02 | Pass for loading and displaying the PLAY page. The application mapped the installed `Xenia CPU Beta/VST/xenia-arm64.so` and the installed module and skin matched the package hashes. |
| PAR-02 | Pass for the touch controls tested. Two RANDOM presses changed the first instance from A001 CS-80 to B087 Space Night and then B034 WarmPad, with bank, preset name and controls following. The highlighted PLAY Q-Link group displayed its four assignments. A touch drag changed Filter 1 Cutoff from 87 through 0 to 37. Physical Q-Link knob movement was not exercised. |
| STA-04 | Pass for a two-instance project. After saving, closing and reopening the test copy, the first instance showed B034 WarmPad with cutoff 37 and the second showed A001 CS-80 with cutoff 57. Both states were also present in the saved project. |
| AUD-01 | Pass for playback after reopening. The stereo track mixer showed signal on both Xenia tracks, with peak readings of -30.01 and -6.87 dB. |
| LIF-01 | The standalone unload passed. New Project restarted ACVS both with the test project and with a blank project that had no beta module mapped. The [in-project removal check](#removing-instances-during-playback) isolates track removal from that project switch. |

Application captures are in `build/cpu-optimization/`, including `beta-random1.png`, `beta-random2.png`, `beta-reopened.png`, `beta-reopened-second.png` and `beta-live-meters.png`.

### Removing instances during playback

On the MPC One Gen 2 with MPC OS 3.10.1.12, the test used Xenia CPU Beta `XenC`, module SHA-256 `aa2049f79d798e0d34c860834e32f6e10a891df4b293af860428fbed20b754fc`. With the skin closed, the four-bar sequence looped while the two plugin tracks were deleted through Track Settings. No transport relaunch or project switch occurred between the two removals. [Akai Track Settings](https://support.akaipro.com/en/support/solutions/articles/69000868179-mpc-3-standalone-sending-a-program-change-message-on-play)

| Running project | ACVS PID / start ticks | DSP A / MC68331 threads | Beta module mappings | Process PSS |
|---|---|---:|---:|---:|
| Before removing the first instance | 23708 / 4374317 | 2 / 2 | 7 | 511,101 KiB |
| After removing Plugin 001 | 23708 / 4374317 | 1 / 1 | 7 | 471,037 KiB |
| After removing Plugin 001-1 | 23708 / 4374317 | 0 / 0 | 0 | 425,989 KiB |

Playback continuity passed. The surviving track produced stereo output in the mixer with a peak reading of −7.27 dB. The same DSP and MC68331 thread IDs remained until that track was removed. ACVS kept the same PID and start time, and all beta mappings disappeared. The `/tmp/xenia.log` descriptor remained open in both the first zero-instance snapshot and the idle check 48 s later. The saved project retained its original SHA-256. Local evidence includes `lif-survivor-meter.png`, `lif-zero-playing.png`, `lif-idle-after-removal.png` and the `instance-*.log` snapshots under `build/cpu-optimization/`.

### Physical Q-Link check

On December 4, the MPC One Gen 2 running MPC OS 3.10.1.12 loaded the same `XenC` module, SHA-256 `aa2049f79d798e0d34c860834e32f6e10a891df4b293af860428fbed20b754fc`. On the saved two-instance test project, the first track's PLAY page showed WarmPad and values 37, 8, 74 and 55 for Filter 1 Cutoff, Filter 1 Resonance, Filter 1 Envelope Amount and Amp Envelope Release. The package maps Screen Q-Links 13–16 to `play_v1`–`play_v4`. The MPC pull-down showed Screen mode and Q-Link 13. [Akai Q-Link controls](https://support.akaipro.com/en/support/solutions/articles/69000880590-mpc-one-g2-troubleshooting-guide)

PAR-02 remains incomplete for physical encoders. After the operator reported turning the top encoder, all four readbacks still matched their starting values. The test did not capture the hardware event or establish why the value stayed at 37. The PLAY group was then explicitly selected for a repeat. Evidence is in `qlink-track-a-before.png`, `qlink-a-1.png` and `qlink-mode.png` under `build/cpu-optimization/`.

The repeat confirmed no visible change after the operator turned the top and second encoders on PLAY. Cutoff and Resonance remained 37 and 8. On FILTER the direct Q-Link 13 assignment is `F1Cutoff` at index 49. The operator confirmed seeing FILTER and turning the top encoder. The cutoff again remained 37. The installed Q-Link file matched the package SHA-256 `b920f7a2c56d11cecd0586433fc733e0675be9ec02c03c454582df2d51418162`. Captures are `qlink-confirmed-cutoff.png`, `qlink-confirmed-resonance.png` and `qlink-filter-confirmed.png`. These results show a failed response on the tested encoders. They leave the source of the failure open.

The MPC system drawer changed its current control from Q-Link 13 to Q-Link 14 when the operator used the second physical knob. This confirms control selection reached the system UI. It does not show whether a rotation delta reached the plugin parameter callback. PAR-02 failed for changes via the two tested encoders. Encoders 3 and 4 and routing on the second instance were not verified. See `qlink-input-before.png` and `qlink-input-after.png`.

A diagnostic `XenC` build (`f48a73dc091b6ec26c8e37ed170a94137b6731ba7eb81e57da81c743b94c8c5c`) logged 420 VST parameter changes from the four encoders in order. The indices were 75, 76, 79 and 139, which resolve to `ArpClock`, `ArpRange`, `ArpNoteOrder` and `Lfo2Symmetry` in Xenia. Touching the PLAY cutoff moved it from 37 to 52. Both test tracks retained the four Vavra assignments in `program.customisable.mapping`, copied when the original test project was derived from a Vavra fixture. The installed Xenia `Q-Links.json` already assigned those positions to 246, 248, 250 and 252. A separate copy named `0 Xenia QLinks.xpj` clears the stored screen mappings on both tracks so the MPC can load the Xenia assignments. The original fixture was preserved. The failing trace is in `build/cpu-optimization/qlink-trace-clockwise-full.log`.

PAR-02 passed for all four physical encoders on PLAY on both tracks in the corrected fixture. The four clockwise turns produced callbacks only at indices 246, 248, 250 and 252 and only on the active instance. Plugin 001 recorded 66 callbacks and displayed 37, 8, 74, 55 before and 51, 24, 90, 75 after. Plugin 001-1 recorded 98 callbacks and displayed 57, 0, 98, 48 before and 76, 27, 127, 68 after. The isolated beta was restored to the non-instrumented build after the encoder check. See `qlink-trace-copy-{a,b}.log` and `qlink-copy-{a,b}-{before,after}.png` under `build/cpu-optimization/`.

### Shared log lifetime

The original beta left `/tmp/xenia.log` open after the last instance was removed and the module disappeared from ACVS. Each engine instance now holds a lease on the shared log. The first instance opens it and the last closes it after its worker has joined. A mutex serializes writes and the open and close transitions.

The ARM64 Release module with the fix, built from the working tree, has SHA-256 `dddb8e12bad5daeaf5d8c977368095cf5ad8d1662bb5abd79feedc8bbe55d7c9`. On the MPC One Gen 2, OS 3.10.1.12, the standalone ARM64 engine test passed three two-instance cycles with alternating removal order and no ROM. Each cycle measured 0 → 1 → 1 → 0 log descriptors via `/proc/self/fd`. The test executable SHA-256 is `27e4e872989045abaec5f08de866f171c4129a40784730740044fe3cd7f9c75e`. The standalone transcript is in `build/cpu-optimization/log-lifetime-mpc.log`.

The non-instrumented Xenia CPU Beta `XenC`, SHA-256 `adfbd80be850945b7dbd0d0a77b97ea1b3ee3a4882d6140a019ec8cba07b107e`, passed the two-instance removal test in the MPC application on December 4. The four-bar sequence looped during both removals. ACVS retained PID 2042 and start ticks 272654. The surviving track produced stereo output in the mixer with a peak reading of −6.66 dB.

| Checkpoint | `/tmp/xenia.log` descriptors | DSP A / MC68331 threads | Beta module mappings |
|---|---:|---:|---:|
| Both instances loaded | 1 | 2 / 2 | 7 |
| Plugin 001 removed | 1 | 1 / 1 | 7 |
| Plugin 001-1 removed | 0 | 0 / 0 | 0 |
| Playback stopped, 20 s after the zero-instance snapshot | 0 | 0 / 0 | 0 |

The saved project retained SHA-256 `83cde7c600ecc451f1cc6a6dca14fc91d391f08bffa868efe906ba1938d53303`. See `instance-log-{two,one,zero,idle}.log` and `log-app-{survivor,zero,idle}.png` under `build/cpu-optimization/`.

### December 4 extended standalone runs

The Release module from `cabbbcf` (SHA-256 `ad315d8276af54a2d16e29597820dcac81fe51c722d4ba4ece7bfe7562ae0e48`) ran on the One Gen 2, firmware 3.10.1.12 with XT ROM 2.33. Each 60-second run used two instances, 128-frame callbacks and a two-second warm-up. CPU is expressed as a percentage of one core. Callback time measures one `processReplacing` call.

| Workload | CPU | Callback p99 / maximum | New dropouts | RMS |
|---|---:|---:|---:|---:|
| Held, 48 kHz, CPU Beta project open | 122.01% | 26.83 / 114.92 µs | 2,238 | 0.19454 |
| Preset changes, 44.1 kHz, CPU Beta project open | 123.86% | 7.00 / 51.63 µs | 2,326 | 0.08071 |
| Held, 48 kHz, app idle at project selection | 121.34% | 8.46 / 224.88 µs | 0 | 0.19897 |

All callback maxima remained within the block periods and the DSP threads occupied cores 4 and 5. The two runs with the CPU Beta project open failed the audio continuity criterion. The single idle run passed that criterion with the same Release module and an equivalent harness build with optional post-unload sampling disabled. Repeat each condition and isolate the application workload before attributing the difference. The short December 3 affinity A/B and these longer runs cover distinct binary revisions and workloads. Full output is in `build/perf-2.2.28/dec04-final.log` and `build/perf-2.2.28/dec04-post.log`.

### Matched runs at project selection and with the CPU Beta project loaded

All four 60-second held-note runs used the same `cabbbcf` Release module, the same harness executable (SHA-256 `720eebd9900628ea594ec6bb7e22644faf2584021efbfb6d9de6c79b1a3bae3a`), two instances, 48 kHz, 128-frame callbacks and a two-second warm-up. The loaded runs held the application's transport stopped on the same saved two-instance CPU Beta project. The harness and the MPC application use separate process-level affinity tables.

| Application | Take | Harness CPU | Callback p99 / maximum | New dropouts | Core 4 busy |
|---|---:|---:|---:|---:|---:|
| Project selection | 1 | 119.43% | 7.88 / 153.42 µs | 0 | 54.3% |
| Project selection | 2 | 121.32% | 8.46 / 297.21 µs | 0 | 47.9% |
| CPU Beta project loaded | 1 | 121.73% | 10.21 / 309.75 µs | 2,208 | 98.7% |
| CPU Beta project loaded | 2 | 122.37% | 11.67 / 149.04 µs | 2,320 | 98.7% |

The loaded runs put a DSP and an MC68331 thread from each process on core 4. Both loaded trials had the great majority of new dropouts on one harness instance and all callbacks completed before the block deadline. The comparison and per-thread CPU deltas are in `build/perf-2.2.28/next-campaign/cpu-{idle,loaded}-release-held-*`.

A separate diagnostic build logged callback cadence and ring delivery for both harness instances. Callback intervals at the 1st and 99th percentiles spanned 0.963–1.037 block periods. The affected instance missed data in 2,532 callbacks across warm-up and measurement. Its 1st-percentile ready ring fill was zero and it returned 324,096 fewer 44.1 kHz engine frames than requested. The other instance missed data in 27 callbacks. The trace is in `build/perf-2.2.28/next-campaign/cpu-loaded-trace-held-1`.

Applying a 4–6 affinity mask to just the two harness MC68331 threads after readiness with `taskset` reduced the new dropout count to 1 and 0 in two repeats with the project still loaded. Harness CPU increased to 130.53% and 130.78% while RMS increased to 0.19663 and 0.19978. The scheduler ran the MCU threads for approximately 24% of a core each. The app retained its original module. The mask intervention traces are in `build/perf-2.2.28/next-campaign/cpu-loaded-flex-held-*`.

A Release candidate with broad MCU affinity from startup (SHA-256 `abf6594269b6ff4462aadc08f5558a196bb23e4541bd2cdad9c56d21072b24d0`) failed in a separate run with the CPU Beta project copy loaded. It counted 8,768 new dropouts, used 137.15% CPU, and measured RMS 0.17216 with callback p99/max of 11.67/62.71 µs. One harness MCU used roughly 49% of a core. That startup change was reverted. It remains to compare a targeted change after readiness with the external affinity intervention using the same project and executable. See `build/perf-2.2.28/next-campaign/cpu-loaded-candidate-held-1.log`.

A second Release candidate kept the original startup pinning and widened the MCU mask after the XT ring warm-up (SHA-256 `83aa063f0a9d9cd82ae0b12f6a63967853a5cfa39bc425c6fd00ac9f90a95d08`). One 60-second run with the same project copy loaded measured 37 new dropouts, 131.37% of one core, RMS 0.19842 and callback p99/max of 10.21/418.26 µs. The case still fails the zero-dropout criterion. Compare with the near-zero external intervention before changing the default affinity. See `build/perf-2.2.28/next-campaign/cpu-loaded-deferred-held-1.log`.

### Worker separation acceptance campaign

The saved loaded-project traces place the DSP, MC68331 and block producer on three fast cores, with core 7 reserved for the host audio thread. With the externally widened MCU masks, cores 4 and 5 still reached about 89% use and the four audio producers across ACVS and the harness took about 40–43% of one fast core in total. The earlier baseline lost frames throughout the 60-second window. The affected instance lost up to seven consecutive callbacks while the host continued requesting them at the expected rate.

The initial candidate kept the boot placement while the firmware started. After at least 2,048 engine frames had been consumed and the live ring had refilled, it kept the DSPs on their assigned cores, let each MCU run on any of the three allowed fast cores and moved the block producer to the allowed efficiency cores. The inherited CPU mask and the reserved host core bounded this change. It retained the reference's 1,024-frame refill target. The companion artefact added 256 frames of refill target, equivalent to up to 5.80 ms of additional queued audio. Both kept the same ring allocation.

| Artefact | Standalone ELF SHA-256 | Isolated application beta ELF SHA-256 |
|---|---|---|
| Reference with the verified bounce change | `fc09dddec66d4dd513b9c5d046ed36ff1e70d86bed930c73cafc6227241b6355` | Existing `XenC` project for concurrent load |
| Separated workers | `e24338c0dd3d8878947db1cd08e85277d587572d74070e104e6708c66748e0aa` | `2f3719b6faa179890141a3f6f3612cfc81c7b75e6e63865c059d76f5f8f91f78` |
| Separated workers with additional headroom | `4a3b739efa168ae0517f9636e71713bb3bc90727f2704982d517d2d9a3af52ec` | `82cc6d799d1cd54cd1bffb17df5021241b8cd4a1720c2d8729ed46ee79fd00e7` |
| Flexible MCU with additional headroom and the original producer placement | `78612fdd0a464c00464bb750d87c86c2259fcc2b43408eea679213b74e9164b9` | `850c7dbd9f8ed11516af3a3f09515f4bdbb1d8d2eb0791d04beb260c6eedb99e` |

Native topology and bounce-mode regressions passed. All ARM64 beta packages passed the SDK validator with zero errors and the 508 known Q-Link warnings. The physical comparison uses the same standalone harness, XT ROM 2.33, 128-frame callbacks, and the saved two-instance reference project loaded with transport stopped. Compare four 60-second runs in ABBA order at 48 kHz. A candidate needs zero new dropouts on each instance, no over-deadline callbacks, and audio output for the full workload. Confirm the selected build with a preset-change run at 44.1 kHz, a 180-second held run, and the two-instance project copy in the application. Test artefacts and the campaign runner are under `build/perf-2.2.28/cpu-final/`.

#### Loaded reference project, 60-second ABBA

The first reference preflight reached the measured interval, then stalled during the first instance close while its notes were still held. Its raw output is archived separately. The rebuilt harness (`2e700e047b266bfe236ffb969ba54f28a4007688ed01afb7647d0e3b5e4d0a60`) reads both final counters before teardown and releases the notes after each measured interval. The reference and candidates use that same harness.

| Take | New dropouts by instance | CPU, percentage of one core | Callback p99 / max | Clean close |
|---|---:|---:|---:|---|
| Reference 1 | 19 / 2,128 | 122.86% | 10.50 / 186.38 µs | Yes |
| Separated 1 | 11 / 12 | 243.21% | 11.67 / 1,763.15 µs | Yes |
| Separated 2 | 41 / 43 | 248.02% | 11.38 / 1,903.44 µs | Yes |
| Reference 2 | 2,369 / 58 | 122.29% | 10.50 / 77.00 µs | Yes |

The separated variant moved both producers to cores 0–3 and reduced fast-core contention. Producers used about 67% of one core each on the first run. The variant still missed audio and its process CPU time approximately doubled. Increasing its refill target to 1,280 frames produced 19 / 15 and 22 / 31 dropouts at 242.72% and 247.10% CPU respectively.

Keeping the producers on their original cores while widening both MCU masks to the full fast group produced 8 / 2 dropouts at 132.40% in the first take. It produced 8,254 / 5 at 140.93% in the second take. In that run one MCU used 51.34% of a core while its DSP used 18.12%, and the harness timed out closing the first instance after recording both counters. The active MCU can poll the DSP during a render. The next variants restrict that MCU to the other fast cores and wait for one second of consumed live audio before changing its affinity. Their 1,280- and 1,536-frame refill targets add up to 5.80 and 11.61 ms of engine queueing respectively. The producer pins and reserved host core are the same as the reference.

#### Move only the MCU sharing the first DSP core

For two instances the second instance's startup MCU normally shares the first DSP core. The candidate moves just that MCU to the allowed efficiency cores after one second of consumed frames and a full live ring. It keeps both producers and DSPs on their existing fast cores. The rebuilt standalone Release matches the tested module byte for byte (SHA-256 `f1d3ca338c7d4c9b01e72e5a396d4dc966e0042f47e7c863d1b7fbe5733c40c2`). The `XenP` beta package uses ELF `e4efaaa7a8e37f19ff9e0f222cb3304790e7560e05d06e99a6de78e13623a0d8` for the application check. The Release and beta packages passed SDK validation with zero errors and the 508 known warnings.

| Workload | Duration | Dropouts by instance | CPU | Callback p99 / max | Onset |
|---|---:|---:|---:|---:|---:|
| Held, 48 kHz, take 1 | 60 s | 0 / 0 | 172.53% | 9.63 / 240.34 µs | 41.06 ms |
| Held, 48 kHz, take 2 | 60 s | 0 / 0 | 174.37% | 9.04 / 232.46 µs | 38.04 ms |
| Preset changes, 44.1 kHz | 60 s | 0 / 0 | 177.79% | 5.83 / 82.54 µs | 34.60 ms |
| Held, 48 kHz, confirmation | 180 s | 0 / 0 | 174.20% | 9.33 / 945.60 µs | 37.29 ms |

The first two held trials lowered core 4 busy time from 98.5% in the first reference run to 82.4% and 83.1%. Total harness CPU time increased because the second MCU used about 64% of an efficiency core. The harness ran its two active instances alongside the two instances in the loaded MPC reference project. Callback time stayed under 2.67 ms at 48 kHz and under 2.90 ms at 44.1 kHz. The 180-second take had no missed callback deadlines, RMS 0.205735 and a clean close. The harness logged 282 float samples whose magnitude exceeded full scale during that take. The new 1,280-frame refill target adds up to 5.80 ms of queued engine audio. The harness read the starting counters after two seconds of warm-up with no test notes. At that point the counters were 0 / 33, 69 / 0 and 35 / 0 across the three held takes, and stayed at those values while the notes played.

#### Playback in the MPC project copy

The December 4 application test used `0 0 Xenia CPU Validation.xpj`, derived from `0 Xenia CPU Beta.xpj` via the corrected Q-Link copy. The two programs retain their saved sounds, note events and settings. The copy clears the inherited Q-Link mappings and points the two tracks to the isolated `XenP` beta. The test looped the four-bar arrangement at 120 BPM with both instrument tracks enabled.

| Track | Sound | Dropouts before | Dropouts after |
|---|---|---:|---:|
| Plugin 001 | B034 WarmPad | 0 | 0 |
| Plugin 001-1 | A001 CS-80 | 0 | 0 |

The two process snapshots span 181.01 seconds with the same application, DSP and MCU thread IDs. Both mixer channels showed audio at the start and end. The plugin counters were read during playback, with the standalone harness stopped. The trace is in `build/perf-2.2.28/cpu-final/app-playback-{start,end}.log` and the mixer and counter captures are in `build/perf-2.2.28/next-campaign/cpu-copy-*.png`. After the check the isolated beta was set aside, the app restarted and the SHA-256 checks confirmed the reference project, test copy and existing CPU Beta package on disk.
