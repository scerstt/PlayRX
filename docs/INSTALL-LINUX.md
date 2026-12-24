# Play RX on Linux

On a **Linux PC with a desktop**, Play RX is an app like on Windows: its own window, **Play RX** in the applications
menu, started when you want it. On a **Raspberry Pi** it runs **headless**: no window, a system service that starts
at every boot, and you use it from a web browser on any computer, tablet or phone on the network
(`http://<the-pi>:8090/`). One script, `linux/install.sh`, installs the packages it needs, builds Play RX and
installs it to `/opt/play-rx`. (A PC can run it as the headless service too: `bash linux/install.sh --service`.)

Reckon on 10 minutes on a PC (20–30 on a Raspberry Pi) the first time.

## What you need

- **64-bit Linux** with `apt`: **Debian 12** or newer, **Ubuntu 22.04** or newer (and Linux Mint, Pop!_OS …),
  or **Raspberry Pi OS 64-bit** (Bookworm or newer). Fedora (`dnf`) and Arch (`pacman`) are tried by the script
  but less tested. Older systems (Ubuntu 20.04, Debian 11) have a compiler and CMake that are too old.
- `sudo` rights (the script asks for your password for the system parts).
- About 2 GB of free disk space, and an internet connection for the packages.
- **RTL8812BU adapters** (TP-Link Archer T4U v3, Cudy AC1300, …) on **USB 3** ports (usually blue). At USB 2 the
  picture stays black.
- **Raspberry Pi:** a **Pi 5** is recommended. A Pi 4 manages **one** adapter at best (its CPU is the limit),
  and it needs good cooling. Use the blue USB 3 ports.

On Linux, Play RX has the Live view, HDZero, recording (new, not tested yet), OBS sources (Browser Source / MJPEG URLs), the
band scan and feed nodes.
Low latency mode, FPV Trackside streams, webcams and USB capture cards are not available on Linux yet. A Linux
box makes a good **feed node**: its adapters' pictures go over the network to Play RX on a Windows PC or Mac.

## 1. Open a terminal

Desktop: open **Terminal** from the applications menu (often **Ctrl+Alt+T**). A Raspberry Pi without a screen:
connect with SSH from another computer, e.g. `ssh you@raspberrypi.local`.

Type or paste each command and press **Enter**. Run them as **your normal user**, not as root and not with
`sudo` in front (the script uses `sudo` itself when needed).

## 2. Get the source

**Recommended: the release's source archive.** It already contains everything (kepyur, its submodules and the
patches applied), so no git is needed. The second line looks up the newest version on the
[Releases](https://github.com/scerstt/PlayRX/releases) page:

```bash
cd ~
V=$(wget -qO- https://api.github.com/repos/scerstt/PlayRX/releases/latest | sed -n 's/.*"tag_name": *"v\([^"]*\)".*/\1/p'); echo "Play RX $V"
wget https://github.com/scerstt/PlayRX/releases/download/v$V/playrx-source-$V.tar.gz
tar xzf playrx-source-$V.tar.gz
cd playrx-source-$V
```

(No `wget`? `sudo apt install wget`. If the second line prints no version, type it yourself, for example `V=0.9.3.65`. Or
download the file in a browser and unpack it from your Downloads folder.)

**Or with git** (for developers):

```bash
sudo apt install git
cd ~
git clone --recursive https://github.com/scerstt/PlayRX.git
cd PlayRX
(cd third_party/kepyur && git apply ../../patches/kepyur-00*.patch)
(cd third_party/kepyur/third_party/wifi-sdr && git fetch -q origin 9433c1fcd2052e2ec57e22eac63f133aed3b8262 && git checkout -q FETCH_HEAD && git apply ../../../../patches/wifi-sdr-000*.patch)
(cd third_party/kepyur/third_party/wifi-sdr/external/devourer && git apply ../../../../../../patches/devourer-000*.patch)
(cd third_party/kepyur/third_party/libusb && git apply ../../../../patches/libusb-0001-winusb-raw-io.patch)
```

## 3. Install

In that folder:

```bash
bash linux/install.sh
```

It shows 6 steps, and everything also goes into `install.log` in that folder:

1. **packages:** compiler, CMake, Ninja, pkg-config, libusb, libjpeg-turbo, xxd (and on a PC WebKitGTK, for the window);
2. **the adapters:** a udev rule so Play RX can use them without root, and Linux's own RTL8812BU Wi-Fi drivers
   (`rtw88_8822bu`, `88x2bu`) blocked so they don't take the adapters (other Wi-Fi cards are not affected);
3. **build;**
4. **install** to `/opt/play-rx`;
5. **a PC:** **Play RX** in the applications menu (a service from an earlier install is switched off); **a Raspberry
   Pi:** the `play-rx` service, started now and at every boot, running as you;
6. the addresses to open.

Options: `--service` runs it as the headless service on a PC too; `--no-service` installs a Pi without the service
(start it yourself with `/opt/play-rx/play-rx`, stop it with Ctrl+C); `--sim` also builds the simulator (see [Trying it without adapters](#trying-it-without-adapters)).

## 4. Open it

- A PC: **Play RX** in the applications menu (or `/opt/play-rx/play-rx` in a terminal). Closing the window quits it.
- In a browser on the same computer: **http://localhost:8090/**
- From another computer, tablet or phone on the same network: **http://&lt;address&gt;:8090/**, using one of the
  addresses the script printed (e.g. `http://192.168.1.50:8090/`), or `http://<hostname>.local:8090/` where
  `.local` names work.

Then plug the adapters into USB 3 ports (if one was already plugged in during the install, unplug it and plug it
back in once). The first time, a short guided setup helps you get a picture (**Settings → Guided setup** opens it again).
Then open **Feeds** and add a feed per transmitter: its picture appears on **Live**.

> Headless (a Pi, or the service) the web page is always open to the network: there is no window to use instead.
> Anyone on your network can open it, so use it on a network you trust. In the app window, other devices reach it
> only with Settings > Network on, as on Windows.

Settings, feeds and adapter names are kept in `~/.local/share/play-rx`, with its log in `log.txt` there.

## Day to day

The app (a PC): start it from the menu, close the window to quit. The service (a Pi, or `--service`):

```bash
systemctl status play-rx            # running?
journalctl -u play-rx -f            # its log, live (Ctrl+C to stop watching)
sudo systemctl restart play-rx      # restart
sudo systemctl stop play-rx         # stop until the next boot
sudo systemctl disable --now play-rx   # stop and don't start at boot any more (enable --now: back on)
```

The **Log** page in the web UI shows the same log.

## Updating

Get the new source archive (step 2) and run `bash linux/install.sh` in the new folder. It stops the service,
installs the new version and starts it again. Your settings stay. The old source folder can be deleted.

## Uninstalling

```bash
bash /opt/play-rx/uninstall.sh
```

It removes the service, `/opt/play-rx`, the udev rule and the driver block (unplug and replug an adapter, or
restart, and it works as a Wi-Fi card again). Your settings stay in `~/.local/share/play-rx`; delete that folder
too for a clean slate. The packages from step 1 stay installed (they are common development packages).

## Trying it without adapters

```bash
bash linux/install.sh --sim
mkdir -p rec
build/linux/gen_testsignal rec/sim_R1 --mhz 5658 --label R1
build/linux/gen_testsignal rec/sim_R3 --mhz 5732 --label R3
sudo systemctl stop play-rx         # the simulator uses the same port, 8090
build/linux/play-rx-sim
```

Run it from the source folder (it finds the test transmitters in `rec/`), open http://localhost:8090/ and add
feeds on R1 and R3. Ctrl+C stops it; `sudo systemctl start play-rx` brings the real one back.

## Troubleshooting

First look at the log: `journalctl -u play-rx -n 100` (or the **Log** page). For install problems, the end of
`install.log` names the step that failed. When asking for help, attach `install.log` and the output of
`journalctl -u play-rx -n 200`, and say which computer and Linux version you have (`cat /etc/os-release`).

### `INSTALL FAILED: apt-get update` / `apt-get install`
Check the internet connection and that `sudo apt update` works on its own; fix what it complains about (a broken
third-party repository in `/etc/apt/sources.list.d/` is the usual cause), then run the script again.
"Unable to locate package xxd": on older Ubuntu/Debian it is in `vim-common` (`sudo apt install vim-common`).

### `INSTALL FAILED: cmake` (`CMake 3.22 or higher is required`) or `compile` with C++20 errors
The system is too old (Ubuntu 20.04, Debian 11). Use Ubuntu 22.04+, Debian 12+ or Raspberry Pi OS Bookworm.

### `INSTALL FAILED: compile` on a Raspberry Pi, or it freezes while building
Usually out of memory. The script already builds with fewer jobs on a small Pi. Close other programs, make sure
the Pi isn't overheating (`vcgencmd measure_temp`), and run the script again: it continues where it stopped.
On a 1–2 GB Pi, more swap helps: `sudo dphys-swapfile swapoff`, set `CONF_SWAPSIZE=2048` in
`/etc/dphys-swapfile`, then `sudo dphys-swapfile setup && sudo dphys-swapfile swapon`.

### `BUILD FAILED`/`INSTALL FAILED: third_party/kepyur is missing`
You downloaded GitHub's green **Code → Download ZIP** (or the automatic "Source code" archives). Those leave out
kepyur. Use **`playrx-source-<version>.tar.gz`** from the release, or `git clone --recursive` (step 2).

### `INSTALL FAILED: the service stopped`
`journalctl -u play-rx -n 50` says why. Common ones:
- *address already in use* / port 8090: something else uses it (another Play RX, or the simulator):
  `sudo ss -ltnp | grep 8090` shows what.
- Start it by hand to see everything: `sudo systemctl stop play-rx; /opt/play-rx/play-rx` (Ctrl+C to stop).

### No adapter listed
1. Is it on the USB bus?
   ```bash
   lsusb | grep -iE "0bda:b812|2357:(0115|0116|012d|0138)"
   ```
   Nothing: cable, hub or port, or it is not an RTL8812BU (an RTL8812AU shows `0bda:8812` and doesn't work).
2. Has a Wi-Fi driver taken it?
   ```bash
   lsmod | grep -iE "8822bu|88x2bu"
   ```
   If that lists a driver: `sudo modprobe -r rtw88_8822bu 88x2bu`, unplug and replug the adapter. The blacklist
   file from the install (`/etc/modprobe.d/play-rx-blacklist.conf`) keeps it off after a restart. A driver
   installed with DKMS under another name: `lsusb -t` shows `Driver=` for the adapter; add a
   `blacklist <that name>` line to the file.
3. Permission ("LIBUSB_ERROR_ACCESS" in the log): the udev rule only applies to adapters plugged in after it was
   installed: unplug and replug, or restart. Check it is there: `cat /etc/udev/rules.d/60-play-rx-rtl8812bu.rules`.

### Black picture, or "no packet within timeout" in the log
The adapter is at **USB 2**. Check:
```bash
lsusb -t
```
The adapter's line must end in **5000M** (USB 3), not **480M**. Use a blue USB 3 port (on a Raspberry Pi the two
blue ones in the middle), avoid unpowered hubs and long extension cables, unplug and replug. Two adapters on one
USB 3 controller is about the limit.

### The picture breaks up, or the Pi gets slow
The CPU can't keep up: on a Pi 4 use one adapter, turn off Diversity and Sparkle repair in Settings, and make sure
it isn't throttling (`vcgencmd get_throttled` should say `0x0`; add a fan/heatsink, use the official power
supply). A Pi 5 or a PC does much better. A slower PC: **Settings → Receivers → Spread decoding over more cores**.

### The picture breaks up after about 30 seconds (a small Intel PC)
Many small PCs and laptops let the processor boost for the first half minute or so, then hold it to a low
long-term power limit: an Intel N100 mini PC drops from 15 W to 9 W, and its cores from ~3 GHz to ~1.4 GHz. Check
while Play RX shows a picture:
```bash
grep MHz /proc/cpuinfo                                                     # the cores' speed now
cat /sys/class/powercap/intel-rapl:0/constraint_0_power_limit_uw            # long-term limit (µW): 9000000 = 9 W
cat /sys/class/powercap/intel-rapl:0/constraint_1_power_limit_uw            # short-term limit
```
If the long-term limit is well below the short-term one and the cores sit far below their top speed, consider
raising it, if the PC's cooling can take it (it runs warmer; watch `sensors` or the temperatures in your desktop's
system monitor). Until the next restart, to the short-term limit:
```bash
cat /sys/class/powercap/intel-rapl:0/constraint_1_power_limit_uw | sudo tee /sys/class/powercap/intel-rapl:0/constraint_0_power_limit_uw
```
For good: in the PC's **BIOS / UEFI setup** (*PL1*, *Power Limit 1* or *Long Duration Power Limit*). Some firmware
locks the limit: then the cores stay slow after the command, and only the BIOS can change it. Play RX doesn't
change this itself.

### Other computers can't open the page
- Use the address from `hostname -I` (`http://<that address>:8090/`); `.local` names don't work on every network.
- A firewall: Ubuntu `sudo ufw allow 8090/tcp`; Fedora `sudo firewall-cmd --permanent --add-port=8090/tcp && sudo firewall-cmd --reload`.

### I want the adapter back as a Wi-Fi card
Uninstall (above), or delete `/etc/modprobe.d/play-rx-blacklist.conf`, then replug the adapter or restart.

### Start again from scratch
```bash
bash /opt/play-rx/uninstall.sh
rm -rf ~/.local/share/play-rx
rm -rf build/linux
bash linux/install.sh
```
