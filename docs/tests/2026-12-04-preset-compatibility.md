# Xenia preset compatibility

## Test setup

On December 4, 2026, an isolated ARM64 VST2 harness ran on an MPC One Gen 2 with firmware 3.10.1.12 and the installed Waldorf Microwave XT ROM. It ran a copy of the previously installed module to save two distinct favourites and a project chunk with cutoff 98. It then opened those files with the candidate built from local worktree changes based on \`09238b4\`. The harness used 44.1 kHz audio and 128-frame blocks.

| Module | VST version code | Parameters | SHA-256 |
| --- | ---: | ---: | --- |
| Installed reference | 1100 | 391 | \`d84b7d255a6c0a07e432e672dd8149cb2df87cf9a03ce5e73a854e21eef15796\` |
| ARM64 candidate | 1101 | 392 | \`2274bc6b18f814314ce561697d6913bb6c9399c04933fad1add794a44e148121\` |

## Project state

- **BLD-01 · Pass for the upgrade contract.** The VST UID \`58656e41\` matched and the previous parameter key order in \`params.lock\` was preserved. The candidate module and repository host-test executable linked for ARM64.
- **STA-01 and STA-03 · Pass for the tested reference.** The candidate restored the bank, preset and cutoff edit from the previous module's chunk. A MIDI note produced audio after recall.
- **STA-02 · Pass for early restoration.** The harness applied the chunk before audio started and issued the host PRESET selection. The project edit was present after the engine settled, before the first played note. Paused save and malformed input were outside this run.

## Favourites

- **CNT-02 and PAR-02 · Pass.** Both existing slot numbers, names and saved sounds were retained. RELOAD restored the active favourite after a cutoff edit. Deleting the earlier slot preserved the later number and sound. Renaming that sound updated the same slot. A fresh instance loaded the retained slot and the vacancy.
- Xenia keeps its existing XNF1 favourite store format and slot positions.
- The installed 1.1.0 stored all sound bytes but omitted the final JSON quote. Identical sound content now matches the original slot across that serialization difference.

## MIDI selection

- **PAR-02 · Pass.** Bank Select left the displayed bank and preset in place until Program Change. The valid subsequent Program Change selected the requested sound. An out-of-range Program Change left the bank and preset in place.

## MPC application

The MPC One Gen 2 application on firmware 3.10.1.12 loaded the candidate SHA-256 listed above from a temporary mount using the installed skin and a copy of the previous-format favourite store. The test used a copy of `0 0 Xenia 1.1.1 Automation.xpj` and its project data with the plugin track preselected. The original project and installed binary passed their SHA-256 checks after the test.

- **STA-03 and STA-04 · Pass for the observed parameters and reference project.** BANK B / 034 WarmPad, resonance 8, and gain 250 matched. Filter 1 cutoff displayed 25 with both the candidate and the previously installed binary on the same project copy. The plugin chunk stores 37, and the project contains automation events. No cutoff difference was observed between these builds.
- **CNT-02 and PAR-02 · Pass for the tested favourite in the MPC PRESET selector.** Selecting `1 Geegaagook  WMF` recalled filter 1 cutoff 27 and resonance 108. The previously installed binary also produced the same Favorites grid error on the project copy.
- **UI-02 · Native Favorites assignment failed.** A long press on an empty slot in the touchscreen Sounds / Favorites grid returned `No plugin selected - cannot save favorite`. Physical pad recall remained unverified because the slot could not be populated. This run checked the installed skin and sampled parameter values on the selected track. It did not include listening tests or a full pass over the project's other tracks.
- **REL-01 · Not run.** The candidate binaries were mounted for this test and the previously installed versions were restored.
