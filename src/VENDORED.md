# Vendored source

- `gearmulator/` (framework/{baseLib,synthLib,hardwareLib}, 3rdparty/libresample, cpu/mc68k, cpu/dsp56300/{dsp56kBase,dsp56kEmu,asmjit,vtuneSdk},
  waldi/common/wLib, waldi/xt/xtLib): from [dsp56300/gearmulator 2.2.28](https://github.com/dsp56300/gearmulator/releases/tag/2.2.28)
  commit `70a8632284e8602c942336a83585394fd23d870e`, with DSP56300 at `8b731966f9792789adc39fe180a8cf68508f816a`,
  mc68k at `cc3693a23fde2ea97aec261198f9e6291ead5e5e` and asmjit at `3577608cab0bc509f856ebf6e41b2f9d9f71acc4`. GPL-3.0.
  Only the libraries needed by the Waldorf Microwave XT are vendored. The root `CMakeLists.txt` builds them with the MPC toolchain.
- MPC adaptations on top of that snapshot:
  - The DSP CMake files select the constexpr evaluation option for GCC or Clang.
  - `MmuHelper` maintains the upstream per-view placeholder behavior and releases the whole reservation on POSIX.
    The initial reservation and the overflow mappings avoid committing physical pages. Backing-store creation failures close the descriptor
    and `MmuArray` releases a failed reservation. `xt::DSP` allocates fallback storage through `dsp56k::Memory` only if the MMU is unavailable.
  - The JIT engine creates the interpreter opcode cache on first interpreted instruction and grows its block pool on demand.
    Writes to program memory still invalidate compiled code and cover aliases, even before the interpreter cache exists.
  - The DSP audio rings in the Xenia build use 2048 frames each. The XT hardware path reserves room for startup input and the device latency cap.
  - After boot, the XT microcontroller waits for DSP host-port changes and completed interrupts. Shutdown releases these waits and the DSP-frame clock wait.
    The XT exposes the DSP and MC68331 worker handles on Linux for placement and CPU measurement per instance.
  - `synthLib` emits the MPC-derived MIDI clock only during playback, restarts it on a seek and preserves the external MIDI clock fallback.
    It keeps the upstream double-precision PPQ and transport events. `device_test` exercises clock start, tempo changes, seeks and fallback.
  - The migrated reference is the optimized 2.2.20 build at `42e3ffe`. See the [CPU benchmark](../docs/cpu-benchmark.md)
    and the [memory benchmark](../docs/memory-benchmark.md) for the previous campaign and test fixtures.
- `skin/parameterDescriptions_xt.json`: gearmulator's `source/waldi/xt/xtJucePlugin/parameterDescriptions_xt.json` (the XT parameter table the Xenia
  editor is built from), unmodified. `tools/gen_params.py` turns it into `vst/params.json` and `src/dsp/xenia_params.h`.
- `skin/xtDefault/`: the art of the "xtDefault" skin of gearmulator's Xenia plugin (theusualsuspects), only the background and the knob filmstrip, unmodified (see CREDITS.md).
- `src/dsp/xenia_engine.cpp`: ours. There is no upstream glue for the XT to adapt (Osirus adapted schwung-virus; schwung-vavra is the microQ's).
  It drives xtLib's `xt::Device` through gearmulator's `synthLib::Plugin` on a thread of MPC's own process.
