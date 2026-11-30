<p align="center"><img src="docs/images/icon.png" width="160" alt="PS2EMU icon"></p>

# PS2EMU — PlayStation 2 emulator for PS4 / PS4 Pro

PS2EMU is a PlayStation 2 emulator written from scratch in C++17. It runs as a homebrew app on
jailbroken PS4 / PS4 Pro consoles (built with the OpenOrbis toolchain) and also builds on Linux
desktop for development and testing.

It opens a console-style **game library**. Put your PS2 BIOS dump and your PS2 game ISOs in their
folders, and the app detects them on launch, names each game and **downloads its cover art
automatically**. Pick a game with ✕ to boot it.

> **Status: early development (v0.09).** The library browser, the BIOS/ISO detection and the
> cover art work. The emulator core has every major PS2 component implemented and unit-tested,
> and the main CPU now has an x86-64 JIT recompiler, but it has **not yet booted a commercial
> game**. See [Roadmap](#roadmap).

## Download

**PS4 package:** get the latest `.pkg` from the
[**Releases page**](https://github.com/johndavey5/PS2-emulator-for-PS4-Pro/releases/latest).
It is also kept in [`release/`](release/) in the repo, with its SHA-256 checksum. Installation
steps are [below](#installing-on-ps4--ps4-pro).

New versions are published to Releases automatically: committing a new
`release/PS2EMU-vX.YY.pkg` triggers the
[release workflow](.github/workflows/release.yml).

## Screenshots

**Game library.** PS2 ISOs are detected, titled and shown with downloaded cover art:

![Game library](docs/images/library.png)

**BIOS selection.** Every BIOS dump in the `bios` folder is identified by region, version and date:

![BIOS select](docs/images/bios_select.png)

**Copy from USB.** The built-in file manager tags PS2 games and BIOS files on your USB drive and
copies them to the correct folders (✕ = copy this file, △ = copy every PS2 file in the folder):

![File manager](docs/images/file_manager.png)

| Copying, with progress and cancel | Done: games are now in the library |
|---|---|
| ![Copying](docs/images/file_manager_copying.png) | ![Done](docs/images/file_manager_done.png) |

**First run.** The app tells you where to copy your BIOS and games:

| No BIOS banner | Trying to play without a BIOS |
|---|---|
| ![First run](docs/images/first_run.png) | ![No BIOS](docs/images/no_bios_message.png) |

**In-game emulator menu** (L3 + R3 on the DualShock 4):

![Pause menu](docs/images/pause_menu.png)

*(Screenshots are from the desktop build, which runs the same UI code as the PS4 build. The
games shown are test ISOs that only contain a `SYSTEM.CNF`. Cover art is downloaded from the
community `xlenore/ps2-covers` collection.)*

## Features

- **Game library** with a cover-art grid. PS2 ISOs are detected automatically, and their titles
  come from the PCSX2 game database (downloaded on first run).
- **Automatic cover art download** (from the `xlenore/ps2-covers` collection), cached on disk.
- **PS4 Pro mode (boost clocks)**: the package declares PS4 Pro "NEO mode" support, so a PS4
  Pro runs the emulator at its full clocks (CPU 2.13 GHz instead of 1.6 GHz) without needing the
  system's Boost Mode setting. The library header shows the mode actually active:
  *PS4 Pro mode: ON*, or a warning if the console isn't a Pro or the mode wasn't granted.
- **Multi-core graphics**: the GS (graphics synthesizer) runs on its own thread, and rasterization
  is split across up to 4 more threads. Each thread owns interleaved 8-line bands, and primitives
  carry a snapshot of their drawing state. Threads sync only where results could differ:
  render-to-texture, a texture that is its own frame buffer, frame/Z buffers aliasing through
  different layouts, VRAM uploads/copies and palette loads. On a 4-core desktop this gives
  2.6× the pixel rate (138 M px/s flat-shaded) and 2.3× end-to-end on a mixed CPU + graphics
  workload. The output is **bit-identical** to the single-threaded renderer: a randomized scene
  with all of those hazards hashes the same with 1, 2, 3, 4 and 7 threads, and ThreadSanitizer
  reports no data races.
- **Fast 1080p presentation**: in game, the emulator image is scaled straight into the PS4's
  1080p output with a fixed-point bilinear scaler, skipping the UI layer. That cut presentation
  from 17.6 ms to ~4.5 ms per frame on a desktop CPU; the old path alone exceeded the 16.7 ms
  budget of a 60 fps frame. Output matches a floating-point bilinear reference within ±2 per
  channel.
- **Built-in file manager (copy from USB)**: press **R1** in the library to browse a USB drive.
  PS2 game ISOs and BIOS dumps are recognized automatically and copied into the right folders
  with one button. The copy shows a progress bar and can be cancelled, and the library updates
  when it finishes. No FTP needed.
- **BIOS detection**: drop any PS2 BIOS dump in the `bios` folder. The app reads its version,
  region and date. Pick one with SQUARE.
- Only **PS2 game ISOs** (`.iso` with a PS2 `SYSTEM.CNF`/`BOOT2`) are listed. PS1 discs and other
  files are skipped.
- Fast boot (skips the BIOS menu and starts the game directly).
- **VU1 recompiler (SSE)**: vector-unit micro-programs, where games do their 3D geometry, are
  compiled to SSE code with the VU's quirks emulated: truncating rounding, no Inf/NaN, exact
  MAC/status/clip flags, and paired upper/lower instruction semantics. A vertex-transform loop
  runs **6.2× faster** than the interpreter (about 210 million instruction pairs/s on a desktop
  CPU, against VU1's ~150 MHz). It is verified against the interpreter on 400 random
  micro-programs, comparing every register, flag and memory word.
- **x86-64 JIT recompilers** for both CPUs (Emotion Engine and IOP). On a desktop CPU the whole
  system now runs a CPU-heavy test workload at **~250% of real PS2 speed**, up from 55% with
  the interpreters. That's headroom for the PS4 Pro's slower Jaguar cores.
  On its own, the EE JIT is **6.4× faster** than the interpreter (about 1,150 PS2 MIPS against
  the PS2's 295). Both JITs are checked by differential testing: random programs (1,000 for the
  EE, 600 for the IOP, including load-delay hazards) must give exactly the same registers and
  memory as the interpreters. On PS4 they use the kernel's JIT shared memory and fall back to the
  interpreters if that isn't available.

## Folder layout

| Folder | PS4 path | Desktop path | Contents |
|---|---|---|---|
| BIOS | `/data/ps2emu/bios` | `./ps2emu_data/bios` | Your PS2 BIOS dump (`.bin`, 4 MB) |
| Games | `/data/ps2emu/isos` | `./ps2emu_data/isos` | PS2 game ISOs (`.iso`) |
| Games (USB) | `/mnt/usb0/ps2emu/isos`, `/mnt/usb1/ps2emu/isos` | — | More ISOs on a USB drive |
| Covers | `/data/ps2emu/covers` | `./ps2emu_data/covers` | Downloaded automatically |
| Config | `/data/ps2emu/config` | `./ps2emu_data/config` | Settings + game title DB |

The folders are created on first launch. Copy files in with FTP (e.g. the GoldHEN FTP server)
or a USB drive. You must dump the BIOS from your own PS2. It is not included.

## Installing on PS4 / PS4 Pro

1. You need a jailbroken console with a homebrew enabler (e.g. GoldHEN).
2. Copy [`release/PS2EMU-v0.09.pkg`](release/PS2EMU-v0.09.pkg) to a USB drive (or your PKG sender) and
   install it with GoldHEN's Package Installer / Debug Settings → Package Installer.
3. Launch **PS2EMU**. On a PS4 Pro the top of the library should say **PS4 Pro mode: ON**. If it
   says OFF, turn on *Settings → System → Boost Mode* as a fallback. Then get your BIOS and
   games in, either way:
   - **Easiest: USB.** Put your PS2 ISOs and BIOS dump on a USB drive (any folder), plug it
     into the PS4, press **R1** in the library, open the drive and press **△** in the folder
     to copy everything. Use **exFAT** for the USB drive, because FAT32 can't hold files over
     4 GB and most PS2 DVD ISOs are bigger than that.
   - **FTP:** copy the BIOS to `/data/ps2emu/bios` and ISOs to `/data/ps2emu/isos`, then press
     △ in the library to rescan.

### Controls (DualShock 4)

| Library | |
|---|---|
| D-pad | Move selection |
| ✕ | Play |
| □ | Choose BIOS |
| △ | Rescan folders |
| R1 | File manager: copy games / BIOS from USB |

| File manager | |
|---|---|
| ✕ | Open folder / copy the selected PS2 game or BIOS |
| △ | Copy every PS2 game and BIOS in this folder |
| ○ | Up one folder (cancels a running copy) |
| L1 | Back to the library |

| In game | PS2 |
|---|---|
| ✕ ○ □ △, D-pad, L1/R1/L2/R2, sticks, L3/R3 | Same buttons |
| OPTIONS | START |
| Touchpad click | SELECT |
| **L3 + R3 together** | Emulator menu (resume / reset / quit to library) |

## Building

### PS4 package

```bash
export OO_PS4_TOOLCHAIN=/path/to/OpenOrbis/PS4Toolchain   # v0.5.2
make -C src/platform/ps4
# -> build-ps4/IV0000-PS2E00001_00-PS2EMULATOR00000.pkg
```

The OpenOrbis `PkgTool.Core` needs libssl 1.1. On newer distros, extract `libssl1.1` somewhere
and point `LD_LIBRARY_PATH` at it for the build.

### Desktop (Linux) + tests

```bash
sudo apt install cmake ninja-build clang lld libsdl2-dev libcurl4-openssl-dev
cmake -S . -B build -G Ninja && ninja -C build
./build/ps2emu_tests build/mips   # CPU tests run real MIPS programs compiled with clang
./build/ps2emu [data_dir]         # keyboard: arrows, X=cross, Z=circle, A=square, S=triangle,
                                  # Space=START, Tab=SELECT, Esc=emulator menu
```

## Architecture

```
src/
  core/            emulation (platform independent)
    ee/            Emotion Engine: R5900 interpreter + x86-64 JIT, 128-bit MMI, COP0, PS2 FPU
    jit/           x86-64 code emitter, executable memory (PS4 JIT shared memory)
    vu/            Vector Units VU0/VU1 (macro + micro mode), VU1 SSE recompiler
    gs/            Graphics Synthesizer: swizzled VRAM, transfers, CLUT, software rasterizer
    iop/           I/O processor: R3000A interpreter + x86-64 JIT, DMA, timers, CDVD, SIO2 + DualShock 2
    gif, vif, dmac, sif, timers, intc, memory, system (scheduler)
  library/         BIOS scanner, ISO9660 reader, game library, cover downloader, USB file copier
  ui/              library UI / app logic, rendered to an RGBA canvas (shared by all platforms)
  platform/sdl     desktop front end
  platform/ps4     PS4 front end (OpenOrbis SDL2 port, sceHttp for HTTPS)
tests/             unit + integration tests (MIPS test programs in tests/mips)
```

## Roadmap

What's needed to actually run games at full speed on PS4 Pro, roughly in order:

1. **BIOS boot bring-up** – boot a real BIOS dump to the browser and fix what breaks (CDVD, SIF
   RPC, IOP module loading). This needs testing against a real BIOS.
2. **Recompiler, part 2**: the EE JIT (v0.02) and IOP JIT (v0.09) are done. Next are native
   FPU/MMI translation, block linking, and a VU1 recompiler. Then testing on PS4 hardware (the
   JIT memory API is resolved at runtime and is untested on a console).
3. **GPU renderer**: multi-core software rendering is done (v0.09). Next is a GPU renderer
   (OpenOrbis ships an OpenGL ES 2 driver, "Piglet") for upscaling and to free the CPU cores.
4. **SPU2 audio** (currently stubbed), **memory cards** (currently reported as absent), IPU (FMV
   video), multithreading (EE / VU1 / GS on separate Jaguar cores).
5. Per-game fixes and a compatibility list.
