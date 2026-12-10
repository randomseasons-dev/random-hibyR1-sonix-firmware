
﻿# randomseasons firmware for the HiBy R1

Custom firmware for the **HiBy R1**, and only the R1. It swaps HiBy's music
app for Sonix Player, an open-source player built with LVGL, and runs on top
of HiBy's official R1 2.0 system.

It started as a fork of [Sonix Player](https://github.com/Tartarus6/sonix-player)
by Tartarus6 and its community (GPL-3.0). 

Everything the player can do is listed in **[FEATURES.md](FEATURES.md)**.

> **HiBy R1 only.** Never flash this on any other player.

<img width="480" height="800" alt="screenshot-20261210-103218" src="https://github.com/user-attachments/assets/7466337b-ec61-4995-9acf-9a46ea05d5b4" />

<img width="480" height="800" alt="screenshot-20261209-181145" src="https://github.com/user-attachments/assets/07ec6709-15f1-4bcd-a13f-86176deedefc" />

<img width="480" height="800" alt="screenshot-20261210-103316" src="https://github.com/user-attachments/assets/4180467a-2bbe-4d7c-8a44-ba21cac7a1d4" />

<img width="480" height="800" alt="screenshot-20261210-103252" src="https://github.com/user-attachments/assets/58fad6e2-9604-44aa-9472-a69a8377484b" />




## Install

IMPORTANT: The firmware should install perfectly from latest 

1. Download `r1.upt` from the
   **[latest release](https://github.com/randomseasons-dev/random-hibyR1-sonix-firmware/releases/latest)**.
2. Charge the player **above 30%**.
3. Copy `r1.upt` to the **root of the microSD card** and put the card in.
4. Start the update:
   - **from this firmware**: Settings > System > Update firmware > From SD card.
5. Wait. It says "Upgrading...", then "Succeeded", and restarts by itself.

another method:
1. Copy `r1.upt` to the **root of the microSD card** and put the card in.
2. Shutdown the device
3. Hold power button + volume up.
The device will flash the firmware automatically while booting up.  

Already running it? Settings > System > Update firmware > **Via internet**
downloads the newest release for you.

**Going back to stock:** flash HiBy's own R1 firmware the same way.

---

## About the R1

| | |
|---|---|
| screen | 480 x 800 |
| DAC | one Cirrus Logic CS43131 |
| headphone output | 3.5 mm |
| DAC options | digital filters, NOS |
| touch | Hynitron CST8xx, open-source driver, two fingers |
| charging | handled by the AXP2101 power chip |
| buttons | all on the right side: power, volume up/down, play/pause, one skip key |
| kernel | custom 4.4.94 from [hiby-custom-kernel](https://github.com/Tartarus6/hiby-custom-kernel) |
| firmware file | `r1.upt` |

The player only ever looks for `r1.upt`, so it can't be offered a file for a
different device.

There are two builds from the same source:

| | file | runs on |
|---|---|---|
| **host** | `sonix_player_host` | your PC, in a window (handy for UI work) |
| **target** | `sonix_player` | the R1 |

---

## Building the PC simulator

The simulator draws the real interface in an SDL window from the same code as
the device. Most UI work happens here.

### What you need

A compiler, make, git and four libraries.

```bash
# Debian / Ubuntu
sudo apt install build-essential git pkg-config \
                 libsdl2-dev libfreetype-dev libopusfile-dev \
                 libwavpack-dev libasound2-dev

# Fedora
sudo dnf install gcc gcc-c++ make git pkgconf-pkg-config \
                 SDL2-devel freetype-devel opusfile-devel \
                 wavpack-devel alsa-lib-devel

# Arch
sudo pacman -S base-devel git sdl2 freetype2 opusfile wavpack alsa-lib
```

### Build and run

```bash
cd sonix-player
make host -j$(nproc)
./sonix_player_host
```

The player reads its text, keys and some pictures from a resource folder. The
easy way to get one is to copy `sonix-packer/assets/R1/usr/resource/` into
`usr/resource/` next to `sonix_player_host`. Without it you'll see raw tags
instead of words (the first log line tells you), and Tidal, Qobuz and Podcast
Index won't work.

The window is 480 x 800, like the R1. Your mouse is your finger. The folder
that stands in for the memory card is your **Documents** folder; to use another
one:

```bash
SONIX_SD_ROOT=/path/to/a/folder ./sonix_player_host
```

### Keys

| key | button |
|---|---|
| `p` | power: tap to toggle the screen, hold for the power menu |
| `u` / `i` | volume up / down |
| `b` | the skip key (next track) |
| `n` | play / pause |
| `m` | previous track (the R1 has no such key; it's here for testing) |

### Other settings

| variable | what it does |
|---|---|
| `SONIX_SD_ROOT` | the folder used as the memory card |
| `SONIX_PANEL` | window size, e.g. `480x800` |
| `SONIX_CONFIG` | where the settings file lives |
| `SONIX_EBOOK_CONFIG` | the ebook reader's settings file |
| `SONIX_LANG_DIR` | a different language folder |
| `SONIX_LOG` | write the log to a file |
| `SONIX_BATTERY_CAPACITY`, `SONIX_BATTERY_STATUS` | two files that fake a battery |
| `SONIX_NO_MOUNT`, `SONIX_NO_SYSSERVER` | leave your PC's own system alone |
| `SONIX_GBDB_DIR` | where the Game Boy ROM databases are |
| `SONIX_AIRPODS_FAKE` | show a pair of AirPods without real Bluetooth |

---

## Building for the R1

Normally this is done by GitHub Actions: **Actions > Build R1 firmware > Run
workflow**. It builds the player, downloads HiBy's official R1 2.0 firmware
and packs `r1.upt` on top of it. HiBy's firmware is never stored in this
repository.

To do it yourself you need everything above, plus `wget`, `texinfo`, `bison`,
`flex` and about 2 GB of disk space.

```bash
cd sonix-player
make target -j$(nproc)
```

The first run takes a while. It builds a MIPS cross compiler, then FreeType and
the audio libraries, then the player. Later runs skip straight to the player.

Everything the R1 doesn't already have is linked in, so the result is one file.
After linking, the build checks that the binary doesn't need anything newer
than the R1's glibc 2.22. That check matters: a binary that needs a newer
glibc builds fine, then won't start, and the player just reboots over and
over.

`sonix_launch` is a tiny helper (no libc) that runs the player and restarts the
device when the player quits, so no shell has to stay in memory.

### Testing a build from the microSD card

Handy while developing: you don't have to reflash for every change.

1. Unlock Developer options (Settings > System > About, tap **Build number**
   five times).
2. Turn on **Run dev build from microSD** in Developer options.
3. Copy your build to the root of the card as `sonix_player` and restart.

On every start the player copies that file to `/tmp` and runs it instead of the
installed one. Turn the switch off, or remove the file from the card, to go
back. If a test build won't start, take the card out (or remove the file) and
the R1 boots normally.

---

## Making the firmware file

The packer only looks in its own folder:

```
sonix-packer/
├── sonix_firmware_packer.sh
├── r1_original.upt          HiBy's own R1 firmware
├── sonix_player             from `make target`
├── sonix_launch             also from `make target` (optional)
├── kernel/xImage-R1         custom kernel (optional)
└── assets/R1/               everything copied into the R1's system
```

`assets/R1/` mirrors the R1's file system, so a file lands at the same path it
has inside the folder:

```
assets/R1/
├── etc/
│   ├── boot-logo/          the boot logo, one per theme and accent colour
│   ├── init.d/             changed start scripts: boot logo, zram, data partition, Wi-Fi, Bluetooth
│   ├── dbus-1/             lets the player talk to the Bluetooth stack
│   └── ssl/                certificates for HTTPS
├── usr/
│   ├── bin/                bluealsa, ntfs-3g, thttpd, Wi-Fi and AirPlay scripts, the launcher script
│   ├── lib/                newer OpenSSL, libupnp, libsndfile and fdk-aac (see below)
│   └── resource/sonix/
│       ├── language/       English.ini
│       ├── components/     system-info.json (required), sealed streaming keys, Game Boy databases
│       ├── fonts/          interface fonts, and Bookerly for the ebook reader
│       └── gui/            pictures loaded at runtime (Flappy Bird, the button photo, QR codes)
└── module_driver/          open-source drivers and their load scripts
```

`system-info.json` must say `"device-name": "HiBy R1"`. The packer checks it,
writes the build stamp into it, and stops if anything is off.

Tools it needs:

```bash
sudo apt install p7zip-full squashfs-tools genisoimage   # Debian / Ubuntu
sudo dnf install p7zip squashfs-tools genisoimage        # Fedora
```

Copy `sonix_player` and `sonix_launch` into `sonix-packer/`, then:

```bash
cd sonix-packer
./sonix_firmware_packer.sh
```

`--strip-debug-tools` also removes HiBy's debugging tools that nothing in the
image uses (about 4.5 MB). See `STOCK_DEBUG_TOOLS` in the script for the list.

What it does, in order:

1. unpacks `r1_original.upt` and its file system
2. removes HiBy's player and installs `sonix_player`
3. renames HiBy's start script to `sonix_player.sh` and points the boot at it
4. copies `assets/R1/` over the system and installs `sonix_launch`; newer
   libraries in `assets/R1/usr/lib` replace HiBy's older copies, and the old
   Wi-Fi driver is swapped for `brcmfmac`
5. removes the stock interface's own files (`litegui`, `layout`, `str`, `fonts`)
6. checks `system-info.json` and stamps the build
7. repacks everything and rebuilds the checksums the recovery system checks
8. writes `r1.upt`

With `kernel/xImage-R1` present, that kernel replaces HiBy's (it can't be
bigger). The kernel comes from
[hiby-custom-kernel](https://github.com/Tartarus6/hiby-custom-kernel), and the
drivers in `module_driver/` are built against it. Most of them are open-source
versions of HiBy's closed drivers, with the same names, so HiBy's load scripts
still work:

| part | driver |
|---|---|
| sound card | `x1600_hiby_r1_sound_card.ko` |
| DAC | `codec_cs43131.ko` |
| screen, touch | `lcd_lg35583.ko`, `cst8xx_touch.ko` (two fingers) |
| keys | `keyboard_adc_multifunc.ko`, `keyboard_gpio_add.ko` |
| LEDs | `leds_pwm_add.ko` |
| USB-C | `tcs1421_add.ko` |
| power and charging | `axp2101.ko` (the player writes the charge limit straight into it) |
| battery gauge | `cw2015.ko` |
| Wi-Fi | `brcmfmac.ko`, `brcmutil.ko`, `bcm_wlbt_power.ko` |
| the rest | `soc_*` controllers, `i2c_gpio_add.ko`, `sa_sound_switch.ko`, `sa_earpods_adc.ko`, `pwm_backlight.ko`, `rmem_manager.ko`, `utils.ko` and friends |

### Newer system libraries

| | HiBy's | ours |
|---|---|---|
| `libssl.so.1.1`, `libcrypto.so.1.1` | OpenSSL 1.1.1f | 1.1.1w |
| `libupnp.so.6`, `libixml.so.2`, `libthreadutil.so.6` | pupnp 1.6.21 | 1.6.25 |
| `libsndfile.so.1` | 1.0.28 | 1.2.2 |
| `libfdk-aac.so.2` | 2.0.1 | 2.0.3 |
| `ntfs-3g` | 2015.3.14 | 2022.10.3 |
| `thttpd` | 2.27 | 2.29 |

Same names and paths as HiBy's, so the programs that use them load them
unchanged. They're built by `sonix-player/tools/system-libs/build.sh` against
the R1's own glibc 2.22 and checked with `abicheck.py`:

```bash
# Ubuntu 24.04
apt install gcc-9-mipsel-linux-gnu binutils-mipsel-linux-gnu libc6-dev-mipsel-cross \
    autoconf automake libtool pkg-config make git perl python3-pyelftools zlib1g-dev
tools/system-libs/build.sh <unpacked R1 system> out
```

Then copy `out/usr/lib` and `out/usr/bin` into `assets/R1/`.

### Streaming keys

Tidal, Qobuz and Podcast Index need app keys, which aren't in this repository.
Bring your own:

1. Copy `sonix-player/streaming-keys.ini.example` to
   `sonix-player/streaming-keys.ini` and fill it in.
2. Seal it: `cd sonix-player && python3 tools/seal_streamkeys.py seal`.
   The first run makes `streaming-keys.key`; keep it, later runs reuse it.
3. Build the player. The key is compiled in, so only that build can open the
   sealed file.

All three files are ignored by git. Sealing keeps the keys out of plain sight,
not out of reach: someone who takes the binary apart can still get them.

You can also put your own Tidal keys in a `tidal-keys.ini` file in the root of
the microSD card (read at startup, so restart after changing it):

```ini
[tidal]
client_id = ...
client_secret = ...
```

The log only says whether the pair is complete, never the values.

---

## Generated files

A few source files are made by scripts and committed, so a normal build needs
no Python. Re-run a script only when its input changes.

| file | made from | script |
|---|---|---|
| `src/gui/shell/icons.c`, `icons.h` | `assets/icons/*.svg`, `*.png` | `tools/svg_to_lvgl.py` |
| `src/system/net/webpage.h` | `web/` | `tools/web_to_c.py` |
| `src/system/device/tzrules.c` | the system's time zone data | `tools/tz_rules.py` |
| `ZAP_POINTS` in `src/system/device/chargescreen.c` | `assets/icons/zap-device-off.svg` | `tools/charge_zap.py` |
| `src/system/input/jpdict_data.c`, `.h` | the dictionary in `lv_ime_jp_lite.c` | `tools/gen_jpdict.py` |

```bash
pip install cairosvg pillow
python3 tools/svg_to_lvgl.py
python3 tools/web_to_c.py
python3 tools/tz_rules.py > src/system/device/tzrules.c
python3 tools/charge_zap.py
python3 tools/gen_jpdict.py path/to/lv_ime_jp_lite.c
```

The Japanese dictionary comes from `lv_ime_jp_lite.c`
(https://github.com/fukuen/lvgl), which includes SKK-JISYO.S
(https://github.com/skk-dev). Both are GPL-3.0; their notices are copied into
`jpdict_data.c` as they are.

---

## What's where

```
.github/                    issue forms and the build workflow
sonix-packer/
├── assets/R1/              everything copied into the R1's system
├── kernel/xImage-R1        the custom kernel
└── sonix_firmware_packer.sh
sonix-player/
├── assets/                 fonts, icons and pictures (icons are baked into icons.c)
├── launcher/               sonix_launch.c
├── rockboxdev/             builds the MIPS cross compiler
├── src/
│   ├── gb/                 Gearboy, the Game Boy emulator (unchanged upstream code)
│   ├── gui/                every screen: library, now playing, settings, Bluetooth, streaming, games...
│   ├── system/             audio, Bluetooth, decoding, power, storage, network, library database...
│   └── main.c              start-up
├── tools/                  the generators above, key sealing, the touch-driver patch, system-libs/
├── web/                    the Wi-Fi transfer web page
└── Makefile
FEATURES.md                 what the player can do
PATCHES.md                  the driver patches
```

---

## Thanks

To [Tartarus6](https://github.com/Tartarus6),
[noisetta](https://github.com/noisetta),
[endgame47](https://github.com/endgame47),
[hkhrithik007](https://github.com/hkhrithik007),
Jepl4r/M4ttia, and everyone in the Sonix Player community who built what this
firmware stands on.

Licensed under the GPL-3.0, like Sonix Player.
