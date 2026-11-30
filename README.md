# PS2EMU — PlayStation 2 emulator for PS4 / PS4 Pro

A PlayStation 2 emulator written from scratch in C++17. It targets jailbroken PS4 / PS4 Pro
consoles (OpenOrbis homebrew toolchain) and also builds on Linux desktop for development.

> **Status: early development.** The library browser, the BIOS/ISO detection and the cover art
> work. The emulator core has every major PS2 component implemented and unit-tested, but it has
> **not yet booted a commercial game**, and the interpreter is too slow for full speed on PS4.
> See [Roadmap](#roadmap).

## Features

- **Game library** with a cover-art grid. PS2 ISOs are detected automatically, and their titles
  come from the PCSX2 game database (downloaded on first run).
- **Automatic cover art download** (from the `xlenore/ps2-covers` collection), cached on disk.
- **BIOS detection**: drop any PS2 BIOS dump in the `bios` folder. The app reads its version,
  region and date. Pick one with SQUARE.
- Only **PS2 game ISOs** (`.iso` with a PS2 `SYSTEM.CNF`/`BOOT2`) are listed. PS1 discs and other
  files are skipped.
- Fast boot (skips the BIOS menu and starts the game directly).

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
2. Install `IV0000-PS2E00001_00-PS2EMULATOR00000.pkg` from Debug Settings → Package Installer
   (or your preferred PKG installer).
3. Launch **PS2EMU** once so it creates `/data/ps2emu/...`, then copy your BIOS and ISOs over.
4. Press TRIANGLE in the library to rescan.

### Controls (DualShock 4)

| Library | |
|---|---|
| D-pad | Move selection |
| ✕ | Play |
| □ | Choose BIOS |
| △ | Rescan folders |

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
    ee/            Emotion Engine: R5900 interpreter, 128-bit MMI, COP0, PS2 FPU
    vu/            Vector Units VU0/VU1 (macro + micro mode)
    gs/            Graphics Synthesizer: swizzled VRAM, transfers, CLUT, software rasterizer
    iop/           I/O processor: R3000A, DMA, timers, CDVD drive, SIO2 + DualShock 2
    gif, vif, dmac, sif, timers, intc, memory, system (scheduler)
  library/         BIOS scanner, ISO9660 reader, game library, cover downloader
  ui/              library UI / app logic, rendered to an RGBA canvas (shared by all platforms)
  platform/sdl     desktop front end
  platform/ps4     PS4 front end (OpenOrbis SDL2 port, sceHttp for HTTPS)
tests/             unit + integration tests (MIPS test programs in tests/mips)
```

## Roadmap

What's needed to actually run games at full speed on PS4 Pro, roughly in order:

1. **BIOS boot bring-up** – boot a real BIOS dump to the browser and fix what breaks (CDVD, SIF
   RPC, IOP module loading). This needs testing against a real BIOS.
2. **EE + VU dynamic recompiler (x86-64 JIT)**. The interpreter runs at about 58% of PS2 speed on
   a fast desktop CPU, so likely 20–25% on the PS4 Pro's 2.1 GHz Jaguar cores. A JIT is needed
   for full speed. (On PS4, JIT memory needs the kernel's JIT shared-memory API, which GoldHEN
   exposes.)
3. **GPU renderer** for the GS (GNM/Vulkan-style on PS4) instead of the software rasterizer,
   with upscaling.
4. **SPU2 audio** (currently stubbed), **memory cards** (currently reported as absent), IPU (FMV
   video), multithreading (EE / VU1 / GS on separate Jaguar cores).
5. Per-game fixes and a compatibility list.
