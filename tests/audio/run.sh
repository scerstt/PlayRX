#!/usr/bin/env bash
# Build and run the standalone analog-audio self-test (no adapter, no sound device, Linux + g++).
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
out="${TMPDIR:-/tmp}/playrx-audio-selftest"
cxx="${CXX:-g++}"
cc="${CC:-gcc}"
rn="$root/third_party/rnnoise"
mkdir -p "$out"
for f in denoise rnn pitch kiss_fft celt_lpc nnet nnet_default parse_lpcnet_weights rnnoise_tables rnnoise_data; do
  "$cc" -O3 -DUSE_WEIGHTS_FILE -I"$rn/include" -I"$rn/src" -c "$rn/src/$f.c" -o "$out/$f.o"
done
rm -f "$out/librnnoise.a"
ar rcs "$out/librnnoise.a" "$out"/*.o
cp "$rn/weights_blob.bin" "$out/rnnoise_weights.bin"
"$cxx" -std=gnu++20 -O3 -pthread -Wall -Wextra ${AUDIO_TEST_CXXFLAGS:-} \
  -I"$root/src/audio" -I"$root/src/platform" -I"$root/third_party/kepyur/native/dsp" -I"$root/third_party/rnnoise/include" \
  "$root/tests/audio/audio_selftest.cpp" \
  "$root/src/audio/audio_demod.cpp" "$root/src/audio/audio_drift.cpp" \
  "$root/src/audio/audio_post.cpp" "$root/src/audio/audio_ai.cpp" "$root/src/audio/audio_spectral.cpp" "$root/src/audio/audio_audiosep.cpp" \
  "$root/src/audio/audio_output.cpp" "$root/src/audio/audio_pipeline.cpp" "$root/src/audio/miniaudio_impl.cpp" \
  "$root/third_party/kepyur/native/dsp/log.cpp" "$out/librnnoise.a" -lm \
  -o "$out/playrx-audio-selftest"
exec "$out/playrx-audio-selftest"