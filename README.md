# Xenia for MPC

An emulation of the Waldorf Microwave XT wavetable synthesizer as a VST2 instrument for **64-bit Akai MPC** standalone devices (MPC Live III and others),
built on Akai's MPC Plugin SDK. It runs the original XT firmware on [gearmulator](https://github.com/dsp56300/gearmulator)'s 68k and DSP56300 emulators
("Xenia" is gearmulator's name for its Microwave XT emulation), with a native MPC screen in the look of the XT's panel and Q-Link control on every page.

![The PLAY page, Classic skin](docs/screenshots/xenia-play.png)

**Version 1.1.1** updates Gearmulator, reduces DSP memory and improves two-instance playback on the MPC One Gen 2. See the [release notes](release/notes-1.1.1.md) and [hardware test record](tested.json) for the applicable devices and checks. Xenia targets 64-bit MPCs and exposes a single part in Multi mode, the XT's power-on state.

The [1.2.0 candidate](docs/tests/2026-12-05-xenia-1.2.0.md) adds Pad Favourites and RELOAD, and distributes DSP workers across all fast cores allowed by the host.

*Xenia is an independent project, not affiliated with or endorsed by Waldorf Music. "Microwave" and "XT" are the names of the instrument it emulates.*

## What's in it
- **Ten pages**: PLAY, BANKS, OSC, AMP & ARP, FILTER, ENV & LFO, WAVE ENV, MOD, SLOTS 1-8 and SLOTS 9-16. Every block of four controls is a Q-Link group
  that the MPC outlines on the page; pages with more controls have sub-pages (press the page key again).
- **PLAY like the XT's front**: an LCD in the teal ellipse (engine status and DSP load; the sound and its bank, which the data wheel steps; the sources of
  Play 1-4, each over its knob: tap one to pick another), the red data dial that steps the sound, big Play 1-4 knobs on leader lines, the keys beside the
  dial, then Voice, Effect and Output.
- **Two skins**, switched with the **SKIN** key on PLAY: **Classic**, the orange XT panel with its red rings, red value rings and red Cutoff and Wavetable
  knobs, and the **Shadow Edition**, the black panel with teal print and teal value rings. The choice applies to every Xenia on the MPC and stays until you switch again.
- **Your own sound banks**: every Microwave XT SysEx dump (`.syx`, or a `.mid` that carries one) in the plugin folder's `xenia/banks/` becomes a bank after
  ROM banks A and B (up to 64 banks of 256 sounds). The BANKS page lists ten banks a page and 30 sounds a page; BANK, PRESET and MIDI program change and bank
  select reach them too. A project saved on a user sound keeps that sound even if the bank file changes later.
- **RANDOM** picks a random sound from every loaded bank.
- **Tempo sync:** set **Arp Tempo** to **External** to follow the MPC transport. Xenia also accepts incoming MIDI clock when the host clock is inactive.
- **Named favourites in MPC's PRESET list**: **+ FAV** opens an on-screen keyboard with the sound's name; edit it and SAVE to store the sound with your edits (up to 64), pick it from the PRESET list on the track or from a
  physical pad with **Pad Favourites**, **− FAV** removes the favourite that is picked, and **RELOAD** restores the selected favourite or bank sound.
- **Projects saved with 0.1.x still load** with their sound and edits. The parameter order is unchanged, so automation and Q-Link assignments carry over;
  only BANK and PRESET now run up to 63 and 255 (for the user banks).

**DSP CLOCK %** (PLAY) is how fast the emulated DSP runs: 100 is the real instrument's speed. Lower it only if the CPU can't keep up (the display shows
dropouts and the DSP load). On a Live III the DSP thread takes about 35% of one of its eight cores at 100, with no dropouts. **GAIN %** is the output level
(default 250; the XT's own output is quiet).

### Pad Favourites

Stop the transport and choose **Chromatic** in MPC Pad Perform. Set the octave so pads 1 and 2 show C0 and C#0. On Xenia's **BANKS** page, select a range under **PAD FAVOURITES**. Pads 1–16 recall the corresponding slots in that range. Empty slots leave the current sound in place. Select **OFF** to play these notes again. Xenia opens projects with Pad Favourites set to **OFF**.

![The BANKS page, Shadow Edition](docs/screenshots/xenia-banks-shadow.png)

## You need your own ROM
No ROM is included, and none may be shared. Put your own Microwave II or XT firmware in `xenia/roms/` inside the plugin folder: the 256 kB `.bin` image
(it starts with the bytes `C0 DE`), or its two 128 kB halves, or an OS update `.mid` next to a full ROM (the highest version wins). The plugin looks when it
starts; until it finds one the display says `No Microwave XT ROM in xenia/roms/`. Sound banks go in `xenia/banks/` (optional). With the older-format zip, the
OpenMPC Plugin Manager's **Your ROMs and files** step can do both for you: it checks each file before copying it (the rules are in `release/userfiles.json`).

## Install
There are two plugin formats. Use one of them, not both: they are the same plugin.

| Plugin format | Zip | How it is installed | Plugin folder |
|---|---|---|---|
| **SDK format** (MPC OS 3.10.1 or later) | `Xenia-<version>-mpc-sdk.zip` | By hand: unzip it, copy the folder `sd88me - VST - Xenia` into `VST2 Plugins` at the root of a drive the MPC can see, turn on **Preferences > Enhancements (Beta) > Enable Enhancements** and **External Plugin Support**, and restart the MPC | `VST2 Plugins/sd88me - VST - Xenia/` on that drive |
| **Older format** (plugins listed in `MPC.settings`) | `Xenia-<version>-mpc-aarch64.zip` | With the **OpenMPC Plugin Manager**, or by hand over SSH with the zip's `install.sh` (needs root access; on a Live III add `-t /nvme/Synths`; the zip's `INSTALL.md` has the details) | `sd88me - VST - Xenia/` in the Synths folder it was installed to |

The zips are on [Releases](https://github.com/sd88me/mpc-vst-xenia/releases).

### Adding your ROM
Your ROM goes in the plugin folder's `xenia/roms/` (the zip already has the folder), for example
`VST2 Plugins/sd88me - VST - Xenia/xenia/roms/`. Sound banks go in `xenia/banks/` (optional).

| Plugin format | How to add your ROM |
|---|---|
| SDK format | By hand: over USB, or with the MPC's file browser. |
| Older format, with the OpenMPC Plugin Manager | Use its **Your ROMs and files** step: it checks each file and copies it into the right folder. Or copy them by hand. |
| Older format, with `install.sh` | By hand: with `scp`, over USB, or with the MPC's file browser. |

### Upgrading
- **SDK format:** copy the new folder over the old one (merge it, don't delete the old folder first) so your ROM and your sound banks, favourites and skin choice stay.
- **Older format:** the OpenMPC Plugin Manager and `install.sh` upgrade in place and keep your ROM and your sound banks, favourites and skin choice.

![The OSC page, Classic skin](docs/screenshots/xenia-osc.png)

## Backing up your favourites and sounds

Your favourites and your own files are kept in the plugin folder on the MPC, not in your projects (a project keeps only the sound its
track uses). Back them up before you update the plugin or MPC OS, reset the device, or move to another MPC. These are the files to keep,
inside the plugin folder `sd88me - VST - Xenia`:

| File or folder | What it holds |
|---|---|
| `xenia-favourites.dat` | your favourites (+FAV) |
| `xenia/banks/` | your sound banks |
| `xenia/roms/` | your ROM |
| `xenia-skin.txt` | your skin choice |

Your ROMs are yours to keep with your backup, but don't share them.

### Where the plugin folder is
It is in `VST2 Plugins` on one of the MPC's drives, or in a Synths folder (`/sdcard/Synths`, or `/nvme/Synths` on a Live III),
depending on how Xenia was installed. Over SSH (root access), this prints its path:

```bash
ssh root@<device-ip> 'find /sdcard /nvme /media -maxdepth 3 -type d -name "sd88me - VST - Xenia" 2>/dev/null'
```

### Backing up
- **The plugin folder is on an SD card or USB drive:** plug the drive into a computer and copy the files above to it.
- **Over SSH**, from a computer: this copies the whole plugin folder into one file, `xenia-backup.tar`. Put the folder that holds the
  plugin folder (the path above without its last part) in place of `<parent folder>`:

  ```bash
  ssh root@<device-ip> 'cd "<parent folder>" && tar cf - "sd88me - VST - Xenia"' > xenia-backup.tar
  ```

### Restoring
Install Xenia first (on the new device, or after the reset or update), then put back only the files above. Don't copy the whole
old folder over the new one: that would put the old version of the plugin back too.

- **From a drive:** copy the files back to the same places in the new plugin folder.
- **Over SSH:** unpack the backup on your computer and send the files back. List only the ones your backup has, and put the new
  plugin folder's path (found as above) in place of `<plugin folder>`:

  ```bash
  mkdir xenia-backup && tar xf xenia-backup.tar -C xenia-backup
  tar cf - -C "xenia-backup/sd88me - VST - Xenia" "xenia-favourites.dat" "xenia/banks" "xenia/roms" "xenia-skin.txt" | ssh root@<device-ip> 'cd "<plugin folder>" && tar xf -'
  ```

Then remove Xenia from its tracks and add it again (or reopen the project), so it reads the restored files.

## Building
Xenia bundles [MPC Plugin SDK 1.1](vendor/mpc-plugin-builder-sdk/VERSION) at upstream revision
[`c2a720c`](https://github.com/inmusic-software/mpc-plugin-builder-sdk/tree/c2a720c87dd68cec2d95fe0382099f9b279c3707).
Set `MPC_SDK` to use another SDK 1.1 checkout. The build uses Bash, Docker (for the ARM64 cross compiler), Python 3 with Pillow,
and a checkout of [mpc-vst-plugins](https://github.com/open-mpc/mpc-vst-plugins) (`MPC_VST`, default `~/mpc-vst-plugins`) for `wrapper/engine.h` and the Open MPC packaging tools.
```
./build.sh              # the SDK plugin folder build/sdk/"sd88me - VST - Xenia" (no ROM)
./build-sdk.sh test     # the offline host test (ASan/UBSan, needs your ROM in ./roms) and the SDK's host_sim
./build-sdk.sh beta     # "Xenia 2 Beta" (its own uid), to install next to the release while testing
./release.sh            # tests, build, both release archives in dist/, and SHA256SUMS
tools/make_tui.py --preview   # the skin, and drawings of every page in docs/skin-preview/
```
`./build-sdk.sh package path/to/xenia.so` stages and validates an ARM64 release binary built with the CMake `xenia_sdk` target.
The validator checks the advertised `file64` target, the ELF ABI, and both skin themes. Xenia requires ARM64 for its JIT.
`./build.sh legacy` builds the historical wrapper when needed.

`tests/host_test.cpp` drives the plugin as an MPC would: identity and parameter order, sound, every kind of parameter, RANDOM, favourites, user banks, the
skin switch, a state round trip, a project chunk saved by 0.1.2 (`tests/make_legacy_chunk.sh` builds 0.1.2 to make it) and a 48 kHz host.

## How it is put together
`src/gearmulator/` is the vendored XT emulation (xtLib, wLib), the 68k and DSP56300 emulators and the JIT; `src/dsp/xenia_engine.cpp` runs `xt::Device` on a
thread of MPC's own process, reads the user banks and caches the ROM's sound names. `src/XeniaPlugin.cpp` is the plugin on the SDK's `mpc::Plugin`: the
parameter table (`tools/gen_sdk_params.py` from `params.lock`, whose order is frozen and only ever appended to), the saved state, favourites and the skin
switch. `tools/make_tui.py` draws both skins from the 1.x page art into one `TUI.json`. Details: `docs/PLAN-SDK-PORT.md`, `src/VENDORED.md`,
`docs/DEVELOPMENT.md`.

## Credits and licences
See [CREDITS.md](CREDITS.md). In short: the emulation is **[gearmulator](https://github.com/dsp56300/gearmulator) / [dsp56300](https://github.com/dsp56300/dsp56300)**
(GPL-3.0), the skin art is the **"xtDefault" skin of Xenia by theusualsuspects** (GPL-3.0), the JIT is **[AsmJit](https://github.com/asmjit/asmjit)** (zlib),
the plugin framework is **Akai's MPC Plugin SDK** (MIT), the fonts are Liberation Sans and Titillium Web (SIL OFL 1.1). Xenia is **GPL-3.0**
([LICENSE](LICENSE)). Not affiliated with or endorsed by Waldorf Music; no ROM is included.
