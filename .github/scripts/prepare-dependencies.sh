#!/usr/bin/env bash
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"

WIFI_COMMIT=9433c1fcd2052e2ec57e22eac63f133aed3b8262
KEPYUR="$ROOT/third_party/kepyur"
WIFI_SDR="$KEPYUR/third_party/wifi-sdr"

apply_patches() {
  local repo=$1
  shift
  for patch in "$@"; do
    tr -d '\r' < "$patch" | git -C "$repo" apply -
  done
}

git -c core.autocrlf=false submodule update --init --depth 1 third_party/kepyur
git -c core.autocrlf=false -C "$KEPYUR" submodule update --init --depth 1 third_party/libusb third_party/wifi-sdr

git -C "$WIFI_SDR" fetch -q --depth 1 origin "$WIFI_COMMIT"
git -c core.autocrlf=false -C "$WIFI_SDR" checkout -q FETCH_HEAD
git -c core.autocrlf=false -C "$WIFI_SDR" submodule update --init --depth 1 external/devourer

apply_patches "$KEPYUR" "$ROOT"/patches/kepyur-00*.patch
apply_patches "$WIFI_SDR" "$ROOT"/patches/wifi-sdr-000*.patch
apply_patches "$WIFI_SDR/external/devourer" "$ROOT"/patches/devourer-0001-windows-usb.patch
apply_patches "$KEPYUR/third_party/libusb" "$ROOT"/patches/libusb-0001-winusb-raw-io.patch
