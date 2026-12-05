# Xenia four-instance CPU and RAM follow-up

Shared queue ticket 26 ran an isolated ARM64 harness on the MPC One Gen 2, firmware 3.10.1.12. The reference and candidate each held four instances for 45 seconds in reference, candidate, candidate, reference order. All runs used the installed XT ROM, 44.1 kHz, 128 frames, and the same two-second callback warm-up. CPU is expressed as a percentage of one core. The harness did not open the editor.

| Metric | Reference | Optimization candidate |
| --- | ---: | ---: |
| Process CPU, median | 288.25% | 295.06% |
| Running PSS, median | 239,517 KiB | 218,931 KiB |
| Peak RSS, median | 548,156 KiB | 527,492 KiB |
| PSS after unloading, median | 22,726 KiB | 14,093 KiB |
| Worst callback p99 / maximum | 6.42 / 337.46 µs | 6.42 / 302.75 µs |
| Missed callback deadlines | 0 | 0 |
| Dropouts during warm-up, both takes combined | 1,149 | 7 |
| New dropouts during the two timed takes | 1,910 | 0 |
| First-note onset, median | 24.56 ms | 35.07 ms |

The candidate used 8.6% less resident memory during playback and 2.4% more CPU time. Both versions returned locked memory to zero after unloading. The candidate kept delivering audio throughout the timed takes. The queue's seven candidate events were all present at the beginning of the second measured take. Startup still exceeds a zero-dropout threshold. This comparison covers the four-instance held-note workload. It leaves preset sweeps and the saved project's Cutoff automation in the MPC application pending.

The reference module SHA-256 is `fa17e23ef72189b37c198f128838b90d279ebbc4591e9abe4d9082021274947e`. The candidate module SHA-256 is `acc5a5e95cae6036bbf9c6a53bc418864c72bb91a5cabf976562f7f8845c0c85`. The application PID stayed unchanged and the temporary test directory was removed.

## Cold-start follow-up

Ticket 42 ran four cold starts of the optimization candidate. Three starts finished and recorded 12, 40 and 23 dropouts during the callback warm-up. The remaining start aborted. The completed runs detected zero further dropouts in the following 12 seconds.

The engine may produce more samples than the ring can hold while it waits on the initial patch. The startup fix retains the newest valid frames and publishes the consumer position before the engine signals readiness. The delay before worker redistribution remains one second of consumed live audio. Ticket 47 tested this fix as ARM64 module `b332137bd9860e2edcbc507d5513aca8726d26eee642d5e0fd9b7aec87ff1451`, alternating with the previous candidate. Its three cold starts completed, with 24, 19 and 7 warm-up dropouts. The previous candidate completed two starts with 8 and 10 warm-up dropouts and aborted once. The detailed log captured a glibc mutex assertion during concurrent initialization. Both builds recorded zero new events during their completed 12-second playing windows.

The startup-ring candidate recorded 218,304–218,336 KiB PSS in play, compared with 218,304–218,308 KiB on the completed reference starts. The local ARM64 package passed with zero errors and 508 pre-existing warnings. The warm-up still fails the zero-dropout threshold. The logs are in the shared hardware session `2026-12-05-perf-qualification-01`.

Ticket 53 repeated both binaries with a signal handler that can log the faulting address and ARM64 program counters. All four cold starts completed, so the intermittent abort did not provide a stack. The reference recorded 10 and 28 warm-up dropouts. The ring candidate recorded 14 and 24. No further dropouts occurred during the four-second timed windows.

Ticket 56 also moved the XT panel callback setup before microcontroller launch and made the shutdown handoff atomic. The exact module SHA-256 is `09117adadf5ed9c3a1c5b8890e9221561e4effffaf26a97c5c5d91618a61706f`. It was compared against the startup-ring candidate from ticket 47. All six four-instance starts completed. Warm-up counts were 9, 15 and 15 on the reference and 17, 18 and 29 with the lifecycle changes. The six timed 12-second windows had zero further dropouts and zero missed callbacks. Running PSS was 218,309–218,321 KiB on the reference and 218,285–218,309 KiB with the changes. Median CPU was 293.87% and 297.47% of a core, respectively. The intermittent abort did not recur on either build in this series. The candidate still fails the warm-up threshold. Its package had zero validation errors and 508 pre-existing warnings. Evidence is in `2026-12-05-perf-qualification-01/xenia-lifecycle.log`.

## Early placement and dedicated DSP cores

On the MPC One Gen 2, ticket 64 moved the selected microcontroller when the firmware was ready. The reference, which waited for a second of consumed audio, had 20, 18 and 35 warm-up dropouts. The early placement had 5, 5 and 23. Both versions recorded zero additional dropouts throughout their timed 12-second windows.

Ticket 66 kept early placement and assigned the four DSP workers to fast cores 4, 5, 6 and 7. All three candidate starts completed without warm-up or playback dropouts and with zero late callbacks. The three early-placement reference runs recorded 10, 5 and 7 warm-up dropouts. Candidate PSS during playback was 218,276–218,324 KiB, and median CPU was 297.46% of one core versus 297.24% on the reference. The candidate module is `ef06d242946a637c346645c7877e7107aed2cd0abd038f9cbca9d839666521ef`. Its ARM64 archive validated with zero errors and 508 existing warnings. This series ran in an isolated harness on the MPC. Evidence is in hardware session `2026-12-05-perf-closure-01`.

## Four tracks in the MPC application

Ticket 71 loaded the exact ticket 66 module in the MPC One Gen 2 application on firmware `3.10.1.12`. The 32-bar Arrangement used four Xenia tracks at 120 BPM. Four DSP threads ran on cores 4, 5, 6 and 7, and all four stereo meters responded during playback. Track D was adjusted to −2.38 dB. The saved project retained four plugin states and the mixer setting. After closing and reopening, all four tracks played again with D at −2.38 dB.

The MPC process used 320.97% of one core over a 12.02-second playback window. Application PSS was 580,280 KiB with four instances and 376,056 KiB after closing. The app returned to the project selector in a new process after each close. The module and its four DSP and four MCU threads were then absent. REL-01, AUD-01, STA-04 and LIF-02 passed. The application cannot report callback deadlines and per-instance underruns for this binary, so the complete PERF-01 measurement remains scoped to the ticket 66 harness. The test installation was removed and the original module hash verified. Evidence is in hardware session `2026-12-05-release-followup-01`.
