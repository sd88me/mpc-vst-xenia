# Pad Favourites

## Operation

In the MPC plugin track, stop the transport. In Pad Perform, select Chromatic and set the lowest row so pad 1 shows C0 and pad 2 shows C#0. Select bank A or use the octave controls to reach those notes. On the plugin's BANKS page, select a range under PAD FAVOURITES. The sixteen pads select the sixteen favourite slots in that range. Empty slots leave the current sound in place. Select OFF to play those notes again. The control opens on OFF when a project is loaded. It shares the same slots as the track's PRESET selector.

The control appends a non-automatable parameter. The VST identity, previous parameter indices, favourite files and existing project state reader retain their formats.

## Verification

- **PAR-02 · Pass, isolated MIDI routing test on Windows.** All 64 slots, channel handling, note-on and note-off pairs, empty request state, normal notes, and playback bypass were checked for this implementation.
- **BLD-01 · Pass, ARM64 QA artifact.** The SDK validator accepted the packaged binary and skin. Hardware evidence is tracked in the shared MPC One Gen 2 queue.
- **CNT-02 and UI-02 · Pass, MPC One Gen 2 firmware 3.10.1.12, queue ticket 15.** The two legacy favourites recalled through PRESET and through the touchscreen Pad Perform grid. The displayed filter cutoff was 27 for slot 1 and 63 for slot 2.
- **STA-03 · Pass for the legacy project fixture.** The copy of `0 0 Xenia 1.1.1 Automation.xpj` reopened on WarmPad in Bank B with cutoff 25, resonance 8 and gain 250, matching the reference hardware observation. PAD FAVOURITES returned to OFF.
- **PAR-02 · Blocked for physical pads.** Ticket 21 recalled slots 1 and 2 through the touchscreen grid (cutoff 27 and 63) on firmware 3.10.1.12 with module SHA-256 `e142e5d2418dc17ed448069f9a9d9a83f25e01a3e1e786eff4dbf07a5bee2eed`. The session had remote access only. Ticket 17 ended without an observed preset change from a physical pad. The original installation and project hashes were verified after the temporary test.
- **STA-04 · Pending for a newly saved project using Pad Favourites.** Save with a known favourite active, reopen the copy, check that the sound is restored and Pad Favourites shows OFF, then verify recorded automation and a Q-Link on playback.

The [Xenia 1.2.0 qualification](2026-12-05-xenia-1.2.0.md) follows up on these cases with the final candidate and includes the two physical pad presses.
