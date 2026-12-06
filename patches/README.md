# Patches to the third-party code

`third_party/kepyur` is a git submodule (kepyur, with its own submodules wifi-sdr, devourer and libusb). Git
records only which upstream commit each one is at; this project's changes to them live here. Apply them to a
fresh checkout (after `git submodule update --init --recursive`):

| Patch | Apply in | What |
|---|---|---|
| `kepyur-0001-comb-luma.patch` … `kepyur-0012-hdzero-90fps.patch` (in order) | `third_party/kepyur` | video decoder: comb filter, sparkle repair, adaptive comb, smooth lines, low latency (line sink, pictures built on their own thread); log format checking on MinGW; HD / Sharp OSD picture per front end (PictureOpts: steady-picture denoise, channel filter, clean OSD colour, still weave); weave field order fixed; two-core decoding (the per-sample filters on one thread, the rest on a second) and denormals flushed to zero; the decoder's own threads inherit a label (set_thread_tag) and call the thread hook, for named threads and the CPU readout; 0010: upstream kepyur's HDZero decoder (`native/dsp/hdz`, from upstream 3c9f51d, unchanged; its notes are upstream's `native/dsp/hdz/README.md`) as the `hdz_dsp` library: 40 MS/s IQ -> 960 x 720 frames (Play League's radio drives it: `src/radio/radio_hdz.cpp`); 0011: the camera's widescreen signal read from the lines above the picture (PAL WSS / NTSC ID-1) into `DecoderStats::wide`; 0012: HDZero front end updated to upstream 66ecb98 (weak signal), plus the 90 fps format (an HDZero Nano 90 at 90 fps: 720 x 536, 284-symbol frames, 66-cell units with 23-cell luma and 10-cell chroma blocks), told apart from 60 fps by the length of the frame header; `FrontEnd::format()` / `Decoder::format()` say which |
| `wifi-sdr-0001-windows.patch`, `wifi-sdr-0002-fixed-gain-20mhz.patch`, then `wifi-sdr-0003-live-gain.patch` | `third_party/kepyur/third_party/wifi-sdr` | 0003: live gain (upstream wifi-sdr b212d7a + 6b70d22): on an 8812BU streaming continuously at fixed gain, a change of gain alone is written while the stream runs (IGI table read, write, read back; one EP0 transfer per bank, a refused one sent again) instead of restarting it: HDZero's gain follows the signal level. 0002: with fixed gain (CCA off) the 8812BU at 20 MS/s tunes a 20 MHz channel again (upstream 8ca1a9f's 40 MHz channel only with the chip AGC: it let twice the band and its noise in). 0001: Windows streaming, late banks behind a USB hub, centre hint, firmware table offload (fast bring-up), late banks dropped mid-run instead of a restart; from fpvDROID (Auburn/fpvDROID#7): USB 3 C2H wedge freed in place by the onboard program, freed packets put back together, late banks skipped, 10 ms restart pause; Play League: `set_usb3_recovery()` turns the in-place recovery on for every platform (default on). **Applies to wifi-sdr 9433c1f** (check it out first) |
| `devourer-0001-windows-usb.patch` | `third_party/kepyur/third_party/wifi-sdr/external/devourer` | synchronous EP0 writes, retries, circuit breaker |
| `libusb-0001-winusb-raw-io.patch` | `third_party/kepyur/third_party/libusb` | WinUSB RAW_IO (Windows only) |

    cd third_party/kepyur && git apply ../../patches/kepyur-00*.patch
    cd third_party/wifi-sdr && git fetch origin && git checkout 9433c1f && git apply ../../../../patches/wifi-sdr-000*.patch
    cd external/devourer && git apply ../../../../../../patches/devourer-0001-windows-usb.patch
    cd ../../../libusb && git apply ../../../../patches/libusb-0001-winusb-raw-io.patch

Regenerate one after changing that code: `git -C <submodule> diff --ignore-submodules > patches/<name>.patch`.
