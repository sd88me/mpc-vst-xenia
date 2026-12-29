# Xenia 1.1.2

- Fixes static in bounce and audio export (#7): when MPC renders faster than real time, the plugin now waits for the emulator
  instead of running out of audio. The method is CharlesBT's, from the bounce pull requests for the other emulator ports.
- Checked offline with `tests/bounce_test.cpp` (live, offline and accelerated takes start at the same places). Not yet confirmed
  with a bounce on an MPC.
