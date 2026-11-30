<p align="center"><img src="docs/images/icon.png" width="140" alt="PS2EMU icon"></p>

<h1 align="center">PS2EMU</h1>
<p align="center"><b>A PlayStation 2 emulator for PS4 / PS4 Pro</b>, written from scratch in C++17</p>

<p align="center">
  <a href="https://github.com/johndavey5/PS2-emulator-for-PS4-Pro/releases"><b>Download the latest PKG</b></a> ·
  <a href="#install-on-ps4--ps4-pro">Install</a> ·
  <a href="#controls">Controls</a> ·
  <a href="#status">Status</a> ·
  <a href="#building">Building</a>
</p>

![Game library](docs/images/library.jpg)

PS2EMU runs as a homebrew app on jailbroken PS4 and PS4 Pro consoles (built with the OpenOrbis
toolchain). It opens a console-style game library where your PS2 games appear with their real
titles and cover art. You can add games by copying ISOs from a USB drive or by **ripping a PS2
disc** from a disc drive, all from the controller with no PC needed.

> **Status: early development (v0.11).** The app, the game library, USB copying and disc ripping
> work, and every major PS2 component is implemented and tested. Commercial games **do not boot
> yet**: booting the real PS2 BIOS still needs bring-up testing. See [Status](#status).

## Features

### A modern, console-style interface
- **Carousel library** like a modern console home screen. The selected game is enlarged with a
  glow, its cover art fills the blurred background, and the title, serial, region, size and
  action buttons sit below.
- Crisp **anti-aliased TrueType text** (Inter font), rounded cards, soft shadows and PlayStation
  button glyphs. Menus render at **native 1080p** on PS4.
- **Automatic cover art and titles.** Every PS2 ISO is identified from its disc serial; titles come
  from the PCSX2 game database and covers are downloaded automatically.
- **BIOS detection.** Each BIOS dump is identified by region, version and date. Pick one with □.

| BIOS selection | First run |
|---|---|
| ![BIOS](docs/images/bios_select.jpg) | ![Empty library](docs/images/empty_library.jpg) |

### Rip PS2 discs into your library
Insert a PS2 disc in a disc drive and the app detects it automatically, shows its title and cover,
and copies it to your library as an ISO with **L1 → ✕**.
- Reads in chunks, retries failed sectors one by one (scratched discs), and shows progress, speed
  and time left. You can cancel at any time.
- The finished image is **verified** (it must mount and carry the disc's PS2 serial) before it
  appears in the library, so a failed or cancelled copy never leaves a broken file.
- Files are named `Title [SERIAL].iso`, e.g. `Final Fantasy X [SLUS-20312].iso`.

| Disc detected | Copying | Done |
|---|---|---|
| ![Disc detected](docs/images/disc_detected.jpg) | ![Ripping](docs/images/disc_ripping.jpg) | ![Done](docs/images/disc_done.jpg) |

> **About disc drives on PS4:** the app watches the optical drive devices `/dev/cd0`–`/dev/cd2`. A
> USB DVD drive works only if your console's firmware or homebrew enabler exposes it as such a
> device; many don't. In that case the Disc drive screen says so
> ([screenshot](docs/images/disc_no_drive.jpg)). You can rip the disc on a PC (any ISO tool) and
> copy it over USB instead. On Linux desktop builds, `/dev/sr0` drives work directly.

### Copy games and BIOS from USB
Press **R1** to browse a USB drive. PS2 game ISOs and BIOS dumps are recognized automatically
(PS1 discs and other files are ignored) and copied into the right folders with one button, or
all at once with △. Copies show live speed and time left, can be cancelled, and the library
updates when they finish.

| Browse USB | Copying |
|---|---|
| ![USB](docs/images/usb_copy.jpg) | ![Copying](docs/images/usb_copying.jpg) |

### Built for speed on the PS4 Pro
- **PS4 Pro mode.** The package declares PS4 Pro ("NEO") support, so a Pro runs it at full clocks
  (CPU 2.13 GHz instead of 1.6 GHz) without the system Boost Mode setting.
- **Three JIT recompilers** (x86-64): the Emotion Engine CPU (6.4× faster than its interpreter),
  the I/O processor, and the VU1 vector unit (SSE, 6.2× faster, with exact PS2 float quirks and
  flags). Each one is verified against its interpreter on hundreds of random programs.
- **Multi-core graphics.** The GS runs on its own thread and rasterizes across 4 more cores
  (2.6× the pixel rate). The output is bit-identical to single-threaded rendering, which is
  verified by test and checked with ThreadSanitizer.
- **Fast 1080p output.** In game, frames are scaled straight to the screen with a fixed-point
  bilinear scaler (17.6 ms → 4.5 ms per frame).

![Pause menu](docs/images/pause_menu.jpg)

## Install on PS4 / PS4 Pro

1. You need a jailbroken PS4 or PS4 Pro with a homebrew enabler (e.g. GoldHEN).
2. Download `PS2EMU-vX.YY.pkg` from the
   [latest release](https://github.com/johndavey5/PS2-emulator-for-PS4-Pro/releases) and
   install it with the Package Installer (GoldHEN or Debug Settings).
3. Launch **PS2EMU**. On a PS4 Pro, the top bar shows **PS4 Pro mode**.
4. Add your BIOS and games:
   - **USB:** put your PS2 BIOS dump and game ISOs on a USB drive (use **exFAT**, because FAT32
     can't hold files over 4 GB), plug it in, press **R1** and then **△** in the folder.
   - **Disc:** insert a PS2 disc in a supported drive, press **L1** and then **✕**.
   - **FTP:** copy files to `/data/ps2emu/bios` and `/data/ps2emu/isos`, then press **△** to rescan.

You must dump the BIOS from your own PS2; it is not included.

### Install troubleshooting
- **"Can't install" / CE-36329-3 / CE-36244-9:** packages up to v0.10 had an invalid title ID
  (`PS2E00001`; PS4 title IDs must be 4 letters + 5 digits) and were missing the OpenOrbis runtime
  modules. Use **v0.11 or newer** (title ID `PSEM00001`).
- Make sure your homebrew enabler is active (e.g. GoldHEN loaded after every reboot) and that
  fake-package installs are allowed (*Debug Settings → Game → Package Installer*, or GoldHEN's
  Package Installer).
- Copy the `.pkg` to a USB drive formatted **exFAT or FAT32**, put it in the drive's root (or a
  `PS4` folder), and check that the download wasn't cut short: compare it with the `.sha256` file
  next to it on the Releases page.
- If an older attempt left a broken entry, delete it from the home screen and install again.
- Still failing? Open an issue with the **exact error code** shown by the console.

### Folders

| Folder | PS4 path | Contents |
|---|---|---|
| BIOS | `/data/ps2emu/bios` | PS2 BIOS dump (4 MB `.bin`) |
| Games | `/data/ps2emu/isos` | PS2 game ISOs (`.iso`) |
| Games on USB | `/mnt/usb0/ps2emu/isos`, `/mnt/usb1/ps2emu/isos` | Also scanned |
| Covers / config | `/data/ps2emu/covers`, `/data/ps2emu/config` | Automatic |

## Controls

| Library | | In game | |
|---|---|---|---|
| ← → | Browse games | PS2 buttons | Same buttons on the DualShock 4 |
| ✕ | Play | OPTIONS | START |
| □ | Choose BIOS | Touchpad click | SELECT |
| R1 | Copy from USB | **L3 + R3** | Emulator menu (resume / reset / quit) |
| L1 | Disc drive | | |
| △ | Rescan folders | | |

## Status

| Area | State |
|---|---|
| App: library, covers, BIOS detection, USB copy, disc ripping | ✅ Working, tested on desktop |
| EE CPU, VU0/VU1, GS, GIF/VIF, DMAC, IOP, CDVD, controllers | ✅ Implemented, unit-tested |
| JIT recompilers (EE, IOP, VU1) | ✅ Verified against interpreters |
| Booting the real PS2 BIOS → games | ❌ Not yet (needs bring-up with a real BIOS) |
| Sound (SPU2), memory cards, FMV (IPU) | ❌ Not yet |
| Tested on real PS4 hardware | ⚠️ Not yet: builds and packages, but no hardware has run it |

**Why no GPU renderer?** OpenOrbis homebrew can only use precompiled system shaders (the PS4
GPU driver has no runtime shader compiler), and its OpenGL ES 2 can't reproduce PS2 blending
exactly. The accurate CPU renderer, spread across the Pro's cores, is used instead.

## Building

### PS4 package
```bash
export OO_PS4_TOOLCHAIN=/path/to/OpenOrbis/PS4Toolchain   # v0.5.2
make -C src/platform/ps4
# -> build-ps4/IV0000-PS2E00001_00-PS2EMULATOR00000.pkg
```
The OpenOrbis `PkgTool.Core` needs libssl 1.1; on newer distros extract `libssl1.1` somewhere and
point `LD_LIBRARY_PATH` at it.

### Desktop (Linux) and tests
```bash
sudo apt install cmake ninja-build clang lld libsdl2-dev libcurl4-openssl-dev
cmake -S . -B build -G Ninja && ninja -C build
./build/ps2emu_tests build/mips     # 126 checks: CPUs, JITs, GS, VU, scaler, USB copy, disc ripping
./build/ps2emu [data_dir] [--size 1920x1080] [--drive /dev/sr0]
```
Desktop keys: arrows, X = ✕, Z = ○, A = □, S = △, Q/W = L1/R1, Space = START, Esc = emulator menu.

New releases are published automatically: committing `release/PS2EMU-vX.YY.pkg` triggers the
[release workflow](.github/workflows/release.yml).

## Project layout
```
src/core/        emulation: ee/ (R5900 + JIT), vu/ (VU0/VU1 + JIT), gs/ (multi-core rasterizer),
                 iop/ (R3000A + JIT, CDVD, SIO2 pads), jit/ (x86-64 emitter), gif, vif, dmac, system
src/library/     BIOS scanner, ISO9660, game library + covers, USB copier, disc drive ripping
src/ui/          app screens, canvas (AA shapes, TrueType text), frame scaler
src/platform/    sdl/ (desktop) and ps4/ (OpenOrbis) front ends
tests/           unit + differential tests (MIPS test programs built with clang)
third_party/     stb_image, stb_truetype, Inter font (OFL), font8x8
```

Cover art comes from the community [xlenore/ps2-covers](https://github.com/xlenore/ps2-covers)
collection and titles from the PCSX2 game database. Screenshots are from the desktop build at
1080p, which runs the same UI code as the PS4 build. The games shown are test images.
