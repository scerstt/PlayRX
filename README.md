# Play RX

**Analog and HDZero 5.8 GHz FPV video on a PC or Mac**, received with cheap **RTL8812BU USB Wi-Fi adapters** used as
software-defined radios. Each adapter receives one quad. Play RX decodes the picture and shows it in its window, in
OBS, in FPV Trackside and (on Windows) as webcams for other programs, and it can record every feed.

**[Download for Windows](../../releases/latest)** · [Mac guide](docs/INSTALL-MAC.md) ·
[Linux guide](docs/INSTALL-LINUX.md) · [Discord](https://discord.gg/CyraVUs38j) (help, news, ideas)

![The Live page with four feeds, recording](docs/img/live.jpg)

*Four simulated feeds on the Live page.*

> **Status: experimental.** It works on the hardware it was developed with (TP-Link Archer T4U v3 and Cudy
> AC1300 adapters on USB 3); other PCs and adapters may behave differently. Not affiliated with Realtek, TP-Link,
> Cudy, Apple, HDZero, OBS or FPV Trackside.

## At a glance

- Up to **8 feeds** at once, analog or **HDZero**, each with its own adapter
- **Diversity, Fusion or fpvDROID:** both antennas of each adapter combined into one cleaner picture. Fusion also cleans up
  each antenna first, for a weak signal or one that reflects off walls and the ground; fpvDROID is the analog decoder of
  the [fpvDROID](https://github.com/Auburn/fpvDROID) app, made for weak signals and light on the processor
- **Low latency mode:** each line drawn the moment it arrives (Windows)
- **Recording** to MP4 with one button
- Ready for **OBS** and **FPV Trackside**, and as **webcams** for Discord, Zoom and others
- **Guided setup** the first time, and a scan that finds your quad's channel

[Install](#install) · [Features](#features) · [Hardware](#hardware) · [Troubleshooting](#troubleshooting) ·
[Slower PCs](#slower-pcs-intel-n100-celeron-older-laptops) · [Build from source](#build-from-source-windows)

## Install

| System | How | Guide |
|---|---|---|
| **Windows** 10 / 11 (64-bit) | Installer from [Releases](../../releases/latest) | [below](#windows) |
| **macOS** 13 or newer, Apple silicon (M1 or newer) | One build script (installs everything it needs with Homebrew) | **[docs/INSTALL-MAC.md](docs/INSTALL-MAC.md)** |
| **Linux** (Debian 12+, Ubuntu 22.04+, Raspberry Pi OS 64-bit) | One install script. An app with its own window on a desktop PC; a service you open in a browser on a Raspberry Pi | **[docs/INSTALL-LINUX.md](docs/INSTALL-LINUX.md)** |

What works where:

| | Windows | macOS | Linux |
|---|---|---|---|
| Live view, OBS sources, HDZero, feed node | ✓ | ✓ | ✓ |
| Recording | ✓ | ✓ (new, not tested yet) | ✓ (new, not tested yet) |
| Low latency mode | ✓ | – | – |
| FPV Trackside (RTMP) | ✓ | ✓ (new, little tested) | – |
| Webcams for other programs | ✓ | – | – |
| USB video receivers / capture cards as feeds | ✓ | – | – |

## Features

### Watching

- **Analog VTX audio (local build):** Settings → 音频 picks one analog feed, its 6.0/6.5 MHz FM sound subcarrier and volume, then applies a pulse limiter, an optional carrier/video-loss squelch, manual and AI-learned sampled-background-noise spectral profiles (independent enable switches; same-domain per-bin max when both are on; manual all-frame capture 1–1800 s; AI features learned from AudioSep with a custom 1–500 MB source cap, stop-at-full and clear/rebuild; 10 ms latency), an optional local **RNNoise** speech stage or an experimental local-GPU **AudioSep** open-domain separator (high-latency, Chinese UI). Transport gate and AI are fail-open, off/dry is bit-exact, and live metrics plus one-click Bypass are available. A separate Settings → 音频 button records the current processed 48 kHz audio to an independent asynchronous 16-bit mono WAV under the DVR folder's `Audio` subfolder, without depending on video recording. Optional manual controls add a soft residual-noise downward expander after all current processing (including RNNoise/AudioSep output), post-expander makeup gain and a peak limiter, with live stage-input RMS/gain readouts. AudioSep runtime is a separate optional local deployment under `%APPDATA%\\Play RX\\audiosep`; pipeline, parameters, limitations and test results: [docs/AUDIO-LOCAL.md](docs/AUDIO-LOCAL.md).

- **Live:** every feed's picture at once. Click one to show it alone, press F11 for full screen, and change a feed's
  channel right on its tile.
- **Feeds:** each has a name, a video system (analog or HDZero) and a channel: Raceband by default; Fatshark, Boscam
  A/B/E and Lowband can be turned on. A feed can also take its picture from another computer running Play RX (a
  **feed node**), and on Windows from a USB video receiver or capture card.
- **16:9 cameras:** **Picture** on each feed is Auto, 4:3 or 16:9. Auto follows the camera's own widescreen signal; many
  FPV cameras don't send one, so pick 16:9 yourself if the picture looks tall and thin.
- **Low latency mode** (Windows): one feed in its own window, each line drawn the moment it arrives instead of a
  whole picture at a time. Click **Low latency** on the Live page (it takes the feed you clicked, else the first);
  F11 or double-click in that window for full screen, which is the lowest latency. The Live page shows how old the
  newest line is, and can pause the other feeds meanwhile.
- **Adapters & scan:** which adapter feeds which slot, names for your adapters, and a scan of the band for transmitters.

### HDZero

Set a feed's **System** to **HDZero** on the Feeds page.

- Modes: **720p60**, **540p90**, **540p60** (narrow band) and **1080p30**. Play RX finds the mode by itself.
- Raceband channels (R1–R8) only.
- It takes about one processor core per feed, and always runs the adapter at 40 MS/s, so it needs a good USB 3 port.
- **HDZero clean-up** (Settings → Picture) repairs the stray wrong squares that weak signal leaves in the picture.
- The decoder is new and has mostly been tested on recordings. If something looks wrong, press **Record signal** on the
  Feeds page and tell us on the [Discord](https://discord.gg/CyraVUs38j).

### Recording

**Record** on the Live page saves every feed as H.264 MP4 files (5 minutes each, a folder per day) until you press it
again. Nothing is recorded before you press it. If a feed is lost, its recording waits for it (10 seconds by default),
then the clip is saved, and a new one starts by itself when the feed is back.

**Settings → Recording** has the folder (by default Play RX in your Videos folder), quality, disk limit (100 GB: the
oldest recordings are deleted first), how long to wait for a lost feed, and whether to record a feed with no signal.
On Linux it needs `ffmpeg`, which the installer adds.

### OBS, FPV Trackside and other programs

- **OBS:** the OBS page has a Browser Source address for each feed (`/pilot/N`, 4:3 at 1440 × 1080), raw MJPEG
  (`/feed/N.mjpg`) and snapshots, with copy buttons and previews. **OBS on / off** at the top of the window blanks the OBS sources
  when you're not streaming.
- **FPV Trackside** (Windows and macOS): each feed as its own RTMP stream. Turn it on in Settings, then in Trackside
  use Video Setup → Add → RTMP Server.
- **Webcams** (Windows): each feed as a camera ("Play RX Pilot 1" …) for Discord, Zoom, OBS, Trackside and so on.
- **Other devices:** the same pages work in any browser at `http://localhost:8090/`. Turn on network access in Settings
  for tablets and other computers (it is always on when Play RX runs as a service on Linux).

### Picture settings

The usual choices are already set. None of these adds a frame of delay.

| Setting | Where | What it does | At first |
|---|---|---|---|
| **HD** | Live page | A steadier picture, with less noise near the edge of range. About a fifth of a core per feed | Off |
| **Diversity / Fusion / fpvDROID** | Live page, Settings → Receivers | Combines both antennas of each adapter. Fusion helps more in a weak or reflected signal and uses up to a fifth of a core per adapter; Diversity about a tenth. fpvDROID decodes analog video with the fpvDROID app's own decoder: strong in a weak signal, and the least processor of all. Or one antenna | Diversity |
| **Weak signal recovery**, **Noise filter**, **Hide static rows** | Settings → Picture | Only with fpvDROID chosen: shapes brought back out of the static, less speckle in plain parts, rows wrecked by interference kept as they were | On |
| **Auto levels** | Settings → Picture | Only with fpvDROID chosen: more contrast from a dull camera | Off |
| **Sharp OSD**, **Clean OSD edges** | Settings → Picture | Crisper on-screen text without coloured fringes | On |
| **Smooth lines** | Settings → Picture | Smooth diagonals, no shimmer | On |
| **Sharper feeds** | Settings → Picture | Less compression to the app and to OBS on the same PC | On |
| **HDZero clean-up** | Settings → Picture | Repairs stray wrong squares | On |
| **Sparkle repair** | Settings → Picture | Patches over the white and black specks of weak analog signal | Off |
| **Static instead of No Signal** | Settings → Picture | Shows the receiver's own static, like goggles do | Off |

### Receiver settings

- **Sample rate:** **20 MS/s** (recommended) streams without dropouts on most PCs. **40 MS/s** gives more margin for
  transmitters that are off frequency, but needs a USB port that never pauses.
- **USB 3 recovery** (on): frees an adapter whose USB link locks up, usually without losing the picture.
- **USB check:** 20 seconds of every adapter's stream, as a report you can copy when asking for help.

### Finding your way

![The guided setup](docs/img/setup.jpg)

- **Guided setup** checks the adapter, helps you get a first picture and shows what OBS or Trackside needs. It opens the
  first time, and from **Settings → Guided setup** at any time.
- **What's new** in the side menu lists what changed in each release.
- The **Log** page shows what the receivers are doing, and how busy the processor is.

## Hardware

- **Adapters:** RTL8812BU dongles. Known to work: **TP-Link Archer T4U v3** (USB id `2357:0115`), **Cudy AC1300**
  ([Amazon UK](https://www.amazon.co.uk/dp/B084DNWSXK), not an affiliate link), and others with Realtek's own id (`0bda:b812`). **TP-Link Archer T3U Plus** (`2357:0138`) is reported working by a
  user; the T3U (`2357:012d`) and the T5U Plus (`2357:0116`) have the same chip and are set up too, but nobody has reported on them yet. The
  RTL8812AU (T4U v1/v2, many AC1200 sticks), Wi-Fi 6/7 dongles and combo Wi-Fi/Bluetooth dongles do **not** work.
- **USB 3**, one port per adapter. At USB 2 an adapter cannot stream fast enough for video. Each needs up to about
  160 MB/s, so plan on at most about two adapters per USB 3 controller. On a Mac or with a hub, use a good
  USB 3 hub: a marginal one drops the adapter back to USB 2 (a black picture).
- **Antennas:** fit a 5.8 GHz antenna to both connectors of each adapter, as Diversity, Fusion and fpvDROID use both.

## Troubleshooting

Find what you see, then do the steps in order. Stop as soon as it works.

- [No adapter is listed](#no-adapter-is-listed)
- [USB 2 · too slow, or a black picture](#usb-2--too-slow-or-a-black-picture)
- [Wrong driver, or it stopped working after a Windows update](#adapter-stopped-working-after-a-windows-update)
- [No signal, but the quad is on](#no-signal-but-the-quad-is-on)
- [The picture stutters or breaks up](#the-picture-stutters-or-breaks-up)
- [The receiver stops every 7 minutes or so](#the-receiver-stops-every-7-minutes-or-so)
- [Windows or an antivirus program warns about the installer](#windows-or-an-antivirus-program-warns-about-the-installer)

These are for Windows. The [Linux](docs/INSTALL-LINUX.md#troubleshooting) and [macOS](docs/INSTALL-MAC.md#troubleshooting)
guides have their own.

### No adapter is listed

1. Plug the adapter straight into a **USB 3** port (usually blue), not through a hub.
2. Close Play RX.
3. Open the **Start** menu, type **Set up adapters** and open **Play RX - Set up adapters**. Click **Yes** when Windows
   asks.
4. It lists the adapters it found. Press **Y**. If it warns that one looks like this PC's own Wi-Fi, press **Enter** to
   leave everything as it is.
5. When it says **Done**, unplug the adapter, plug it back in and start Play RX.
6. If the tool found **none**, try another USB port. Still none: the adapter probably has another chip. Only **RTL8812BU**
   works, see [Hardware](#hardware).

### USB 2 · too slow, or a black picture

1. Plug the adapter straight into a **USB 3** port (usually blue): no hub, no long cable.
2. Open **Adapters & scan**, press **Rescan USB** and look at the **Link** column.
3. Still **USB 2**? Try every other USB 3 port, one at a time, and rescan after each.
4. **USB 2** in every port? Windows may have changed the driver: do
   [these steps](#adapter-stopped-working-after-a-windows-update).

### No signal, but the quad is on

1. Check that the quad's video transmitter is on, with its antenna fitted, and not in pit mode.
2. Check that both antennas on the adapter are screwed on, and are for 5.8 GHz.
3. Check that the feed is on the same channel as the quad. Not sure? With a spare adapter, open **Adapters & scan** and
   press **Scan the bands** to find it.
4. On the **Feeds** page, check the feed's **System**: analog or HDZero.
5. Bring the quad within a few metres, but not closer than 2 m. A picture now means the signal was too weak.

### The picture stutters or breaks up

1. Bring the quad closer. If the picture is clean now, it was the signal, not the PC.
2. On a laptop, plug in the charger and set Windows **Power mode** to **Best performance**.
3. In **Settings → Receivers**, turn on **Spread decoding over more cores** and turn off **HD**.
4. With several adapters, spread them over more USB ports: at most two per USB controller.
5. Still not good: see [Slower PCs](#slower-pcs-intel-n100-celeron-older-laptops).

### The receiver stops every 7 minutes or so

The **Log** page says `deadline`. This was fixed in 0.9.3.65: install the newest version from [Releases](../../releases).

### Windows or an antivirus program warns about the installer

1. Check that you downloaded it from this page's [Releases](../../releases). If not, delete it and download it there.
2. The installer isn't code-signed, so a warning is possible. In the blue **Windows protected your PC** window, click
   **More info → Run anyway**.
3. Don't want to run it? You can [build it yourself](#build-from-source-windows).

Still stuck? Ask on the [Discord](https://discord.gg/CyraVUs38j) or open an [issue](../../issues), with the text of the
**Log** page and your Play RX version.

## Slower PCs (Intel N100, Celeron, older laptops)

Each feed's video is decoded live, and that takes a good share of a processor core. If the picture stutters, breaks
up or the log shows `decode` near 100%:

- **Settings → Receivers → Spread decoding over more cores:** each feed's work shared across more of the
  processor's cores instead of one doing most of it. The same picture.
- A laptop: keep it on its **charger**, and set Windows **Power mode** to **Best performance**.
- Turn off **HD**, then change **Fusion** to **fpvDROID** (the lightest for analog) or **Diversity**, if it still struggles (each takes processor time). HDZero feeds take the most: about
  a core each.
- **The processor's power limit.** Many small PCs and laptops let the processor boost for the first half minute
  or so, then hold it to a low long-term power limit: an Intel N100 mini PC, for example, drops from 15 W to 9 W
  and its cores to well under half speed. If the picture is fine at first and **breaks up after about 30 seconds**,
  this is the likely cause. Consider raising the long-term limit in the PC's **BIOS / UEFI setup** (look for
  *PL1*, *Power Limit 1* or *Long Duration Power Limit*), for example to the short-term limit (*PL2*). Only if the
  PC's cooling can take it: it runs warmer. Play RX doesn't change this itself. On Linux it can also be raised
  until the next restart without the BIOS: see [docs/INSTALL-LINUX.md](docs/INSTALL-LINUX.md#the-picture-breaks-up-after-about-30-seconds-a-small-intel-pc).

## Windows

Windows 10 or 11, 64-bit, with the Microsoft Edge WebView2 Runtime (part of Windows 11 and most Windows 10 PCs).

1. Download `PlayRX-Setup-<version>.exe` from [Releases](../../releases/latest).
2. Run it. The installer isn't code-signed, so Windows SmartScreen may say *Windows protected your PC*: click
   **More info → Run anyway**.
3. Plug the adapters in **before** installing and leave **Set up the USB adapters now** ticked. Play RX drives
   the adapters itself through libusb, so they need Windows' generic **WinUSB** driver instead of their Wi-Fi
   driver. The installer lists every RTL8812BU plugged in and asks before it changes them; it warns when one looks
   like the PC's own Wi-Fi (then choose No). A new adapter later: Start menu → **Play RX - Set up adapters**. An
   adapter set to WinUSB no longer works as a Wi-Fi card until its Wi-Fi driver is reinstalled. Don't use Zadig for
   this: with every device listed, one wrong pick replaces the driver of the PC's own Wi-Fi, Bluetooth or keyboard. If an adapter stops working after a Windows update, see
   [below](#adapter-stopped-working-after-a-windows-update).
4. Start Play RX. The first time, a short guided setup checks the adapter and helps you get a picture (Settings →
   **Guided setup** opens it again). Then add a feed per transmitter on the **Feeds** page, and the pictures appear on
   **Live**.

**Updating:** run the new installer over the old version. Your settings and feeds stay.

Settings, feeds and adapter names are kept in `%APPDATA%\Play RX`. Uninstalling leaves them.

## Adapter stopped working after a Windows update

Windows Update sometimes puts a normal Wi-Fi driver on a receiver adapter. The adapter then shows **Wrong driver** or
**USB 2 · too slow** and gives no picture. These steps remove that driver and put the receiver driver back. They take
about 5 minutes.

**Easier in the app:** open **Adapters & scan** → **Adapter not working?** → **Wrong driver**. It has the same steps, with
a box for your driver file that fills in the commands for you.

### Step 1: Open Terminal as administrator

1. Right-click the **Start** button.
2. Click **Terminal (Admin)**. On Windows 10 it is called **Windows PowerShell (Admin)**.
3. Click **Yes** when Windows asks. Keep this window open: every command below goes into it.

### Step 2: Check which driver the adapter has

1. Plug in all your receiver adapters.
2. Copy this, paste it into Terminal and press **Enter**:

   ```powershell
   Get-CimInstance Win32_PnPSignedDriver | Where-Object DeviceID -match 'VID_0BDA&PID_B812|VID_2357&PID_(0115|0116|012D|0138)' | Format-List DeviceName, DriverProviderName, DriverVersion, InfName
   ```

3. Look at **DriverProviderName** for each adapter:

   | You see | What to do |
   |---|---|
   | `libwdi` | This adapter has the right driver. If they all say libwdi, the driver is not the problem: stop here and try another USB 3 port |
   | Anything else, usually `Realtek` | This adapter has the wrong driver. Find its **InfName**, for example `oem106.inf`, and go to step 3 |
   | Nothing at all | Windows does not see an RTL8812BU adapter. Plug it into another USB port and run the command again |

### Step 3: Write down the driver file

Write down the **InfName** of the adapter with the wrong driver. The number is different on every PC, so don't use one
from a video or from someone else. In steps 4 and 5, put yours in place of `oemNN.inf`.

- **Never** use the InfName of an adapter that says `libwdi`: that is the receiver driver.
- If the InfName does not start with `oem`, it is Windows' own copy and can't be removed: go to step 6.

### Step 4: Check that nothing else uses it

**Don't skip this on a laptop.** A few laptops have Wi-Fi inside that uses the same driver.

1. **Unplug every receiver adapter.** Leave everything else plugged in.
2. Put your file in place of `oemNN.inf`, then run this in Terminal:

   ```powershell
   Get-CimInstance Win32_PnPSignedDriver | Where-Object InfName -eq 'oemNN.inf' | Format-List DeviceName, DeviceID
   ```

   | You see | What to do |
   |---|---|
   | Nothing at all | Only your receivers use this driver. **Plug them back in** and go to step 5 |
   | Any device | **Stop. Don't do step 5.** That device needs this driver: it is this PC's own Wi-Fi or another Wi-Fi adapter. Plug the receivers back in and go to step 6 |

### Step 5: Remove the wrong driver

1. Close Play RX.
2. Put your file in place of `oemNN.inf`, then run this in Terminal:

   ```powershell
   pnputil /delete-driver oemNN.inf /uninstall /force
   ```

   | You see | What to do |
   |---|---|
   | Driver package deleted | Go to step 6 |
   | Access is denied | Terminal was not opened as administrator. Do step 1 again, then this step |
   | The file can't be found | The number is wrong or has changed. Do steps 2 and 3 again |

### Step 6: Put the receiver driver back

1. Check that Play RX is closed and your receiver adapters are plugged in.
2. Open the **Start** menu, type **Set up adapters** and open **Play RX - Set up adapters**. Click **Yes** when Windows
   asks.
3. It lists the adapters it found. Press **Y**. If it warns that one looks like this PC's own Wi-Fi, press **Enter** to
   leave everything as it is.
4. When it says **Done**, unplug the adapters and plug them back in.

### Step 7: Check that it worked

1. Start Play RX and open **Adapters & scan**.
2. Look at the **Link** column:

   | You see | What to do |
   |---|---|
   | USB 3 | Fixed |
   | Wrong driver | Windows had a second copy of the Wi-Fi driver. Do the steps again from step 2: the InfName will be a different one |
   | USB 2 · too slow | The driver is right now, but the port is too slow. Plug the adapter straight into another USB 3 port |

### If it keeps coming back

Windows Update may install the driver again. On **Windows Pro** you can stop that. It also stops all other driver updates
from Windows Update, so it is your choice. Windows Home has no such setting: do the steps again if it happens.

1. Open the **Start** menu, type **gpedit.msc** and press **Enter**.
2. Open **Computer Configuration → Administrative Templates → Windows Components → Windows Update → Manage updates offered
   from Windows Update**.
3. Open **Do not include drivers with Windows Updates**, choose **Enabled** and click **OK**.

### If this PC's own Wi-Fi stopped working

Nothing is broken: it only needs its driver back.

1. Get online another way: a network cable, or a phone on a USB cable with **USB tethering** on.
2. Unplug the receiver adapters.
3. Right-click the **Start** button and open **Device Manager**.
4. Look under **Universal Serial Bus devices**. If the Wi-Fi card is there, right-click it, choose **Uninstall device**,
   tick the box that also removes its driver, and click **Uninstall**.
5. Click **Action → Scan for hardware changes**. Windows often finds the Wi-Fi driver by itself.
6. Still no Wi-Fi? Open **Settings → Windows Update → Advanced options → Optional updates → Driver updates**, or get the
   Wi-Fi driver from the laptop maker's support page.

## Build from source (Windows)

macOS and Linux: the scripts in the guides above build from source for you.

In an [MSYS2](https://www.msys2.org) **UCRT64** shell:

```bash
git clone --recursive https://github.com/scerstt/PlayRX.git && cd PlayRX
scripts/setup-msys2.sh            # GCC, CMake, Ninja, libusb, webview, NSIS (once)
scripts/build-libusb.sh           # libusb with WinUSB RAW_IO, needed for 40 MS/s (once; optional at 20 MS/s)
# kepyur is used unchanged upstream plus the patches in patches/ (see patches/README.md):
(cd third_party/kepyur && git apply ../../patches/kepyur-00*.patch)
(cd third_party/kepyur/third_party/wifi-sdr && git fetch -q origin && git checkout -q 9433c1f && git apply ../../../../patches/wifi-sdr-000*.patch)
(cd third_party/kepyur/third_party/wifi-sdr/external/devourer && git apply ../../../../../../patches/devourer-000*.patch)
(cd third_party/kepyur/third_party/libusb && git apply ../../../../patches/libusb-0001-winusb-raw-io.patch)
cmake -S . -B build -G Ninja
cmake --build build
```

That gives `build/PlayRX.exe`, `build/PlayLeagueCam.dll` (the virtual cameras; the name is historical) and
`build/PlayRX_sim.exe`. Each release also has `playrx-source-<version>.tar.gz`: the same source with the
submodules and patches already in place, so it builds without git or `git apply` (this is also what the macOS
and Linux guides use).

- **Without hardware:** `PlayRX_sim.exe` runs the whole app with simulated adapters and transmitters. Make test
  transmitters first, e.g. `mkdir rec && build/gen_testsignal.exe rec/sim_R1 --mhz 5658 --label R1` (and
  `rec/sim_R3 --mhz 5732 --label R3` …); the simulator uses every `rec/sim_*.cs16` (with its `.json`).
- **The installer:** `scripts/build-libwdi.sh` (the driver step, optional), then `scripts/package.sh` →
  `dist/PlayRX-Setup-<version>.exe`. `scripts/make-source.sh` → `dist/playrx-source-<version>.tar.gz`.
- **The adapter's on-chip programs** (small MIPS programs that run on the adapter's own CPU) come prebuilt in
  `fw/prebuilt-fw`. To assemble them from wifi-sdr's source instead: `scripts/setup-msys2.sh --mipsel`, then
  `cmake -S . -B build -G Ninja -DARX_ASSEMBLE_FW=ON -DMIPS_AS=/opt/mipsel/bin/mipsel-linux-gnu-as -DMIPS_LD=/opt/mipsel/bin/mipsel-linux-gnu-ld -DMIPS_OBJCOPY=/opt/mipsel/bin/mipsel-linux-gnu-objcopy`.

## Credits and licence

Play RX is built on [kepyur](https://github.com/gilankpam/kepyur), which does the radio and the video decoding through
[wifi-sdr](https://github.com/gilankpam/wifi-sdr) and [devourer](https://github.com/OpenIPC/devourer). Its HDZero decoder and
much of its USB 3 recovery come from [fpvDROID](https://github.com/Auburn/fpvDROID) by Auburn.

Thank you to [gilankpam](https://github.com/gilankpam) (kepyur), [snokvist](https://github.com/snokvist) (most of wifi-sdr,
the adapter's raw signal), [OpenIPC](https://github.com/OpenIPC) (devourer), [Auburn](https://github.com/Auburn) (fpvDROID) and
[Uncle-Wade](https://github.com/Uncle-Wade), who brought fpvDROID's steady fields in a weak signal to Play RX.
The fast adapter start, the quicker reconnects and the fewer stream restarts come from Uncle-Wade's own fork.

Play RX is free software under the **GNU General Public License, version 2** ([LICENSE](LICENSE)), as required by
wifi-sdr and devourer, which it is built on. It comes with no warranty. Built with:

| Component | Licence |
|---|---|
| [kepyur](https://github.com/gilankpam/kepyur) (decoder, radio) | GPL-2.0 |
| [wifi-sdr](https://github.com/gilankpam/wifi-sdr) (raw samples from the adapter) | GPL-2.0-only |
| [fpvDROID](https://github.com/Auburn/fpvDROID) (the analog decoder behind the fpvDROID choice, HDZero decoder, USB 3 recovery, antenna alignment, steady fields in a weak signal) | GPL-2.0 |
| [devourer](https://github.com/OpenIPC/devourer) (userspace Realtek USB driver) | GPL-2.0 |
| [libusb](https://libusb.info) | LGPL-2.1 |
| [libwdi](https://github.com/pbatard/libwdi) (driver setup in the Windows installer) | LGPL-3.0 |
| [webview](https://github.com/webview/webview) (the window: Microsoft Edge WebView2 on Windows, WKWebView on macOS) | MIT |
| [libjpeg-turbo](https://libjpeg-turbo.org) (macOS, Linux) | IJG / BSD-style |
| winpthreads (MinGW-w64 runtime, Windows) | MIT-style |

devourer contains Realtek's firmware for the RTL8822B chip (as a C array), which ends up inside the Play RX
program. That firmware is Realtek's, not covered by the GPL; it is distributed as devourer distributes it. See
[NOTICE.txt](NOTICE.txt).
