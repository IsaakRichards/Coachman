#!/bin/sh
# Fetches the neural-voice RUNTIME (the sherpa-onnx library and header, espeak-ng-data
# and the shared tokens.txt) into third_party/piper. The voice models themselves are
# NOT bundled — the app downloads them in-app (Settings -> Voices). Only for aarch64
# (the only arch with a prebuilt sherpa-onnx library, and the Callback's arch); for any
# other arch it does nothing, and the app falls back to the English Flite voice.
#
# Runs on the build host (needs curl, tar), not inside the SDK image —
# like fetch-flite.sh / fetch-openh264.sh.
set -eu

arch="${1:-aarch64}"
sherpa_ver=1.13.8
root=$(cd "$(dirname "$0")/.." && pwd)
dir="$root/third_party/piper"
stamp="runtime-sherpa-$sherpa_ver"

[ "$(cat "$dir/.coachman-stamp" 2>/dev/null)" = "$stamp" ] && exit 0
if [ "$arch" != "aarch64" ]; then
    echo "fetch-piper: arch '$arch' has no prebuilt sherpa-onnx; skipping (English voice only)"
    exit 0
fi

rm -rf "$dir"
mkdir -p "$dir/lib" "$dir/include"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"

echo "fetch-piper: sherpa-onnx $sherpa_ver (aarch64) library + header"
curl -fsSL --retry 6 --retry-delay 3 --retry-all-errors -o sherpa.tar.bz2 \
  "https://github.com/k2-fsa/sherpa-onnx/releases/download/v$sherpa_ver/sherpa-onnx-v$sherpa_ver-linux-aarch64-shared-cpu-lib.tar.bz2"
tar xjf sherpa.tar.bz2
cp -av sherpa-onnx-v$sherpa_ver-linux-aarch64-shared-cpu-lib/lib/*.so* "$dir/lib/"
curl -fsSL --retry 6 --retry-delay 3 --retry-all-errors -o "$dir/include/c-api.h" \
  "https://raw.githubusercontent.com/k2-fsa/sherpa-onnx/v$sherpa_ver/sherpa-onnx/c-api/c-api.h"

echo "fetch-piper: espeak-ng-data + tokens.txt (from a sherpa Czech Piper model archive)"
curl -fsSL --retry 6 --retry-delay 3 --retry-all-errors -o jirka.tar.bz2 \
  "https://github.com/k2-fsa/sherpa-onnx/releases/download/tts-models/vits-piper-cs_CZ-jirka-medium.tar.bz2"
tar xjf jirka.tar.bz2
cp -a vits-piper-cs_CZ-jirka-medium/espeak-ng-data "$dir/"
cp -a vits-piper-cs_CZ-jirka-medium/tokens.txt "$dir/"
# The voice models (cs_CZ-kasandra etc.) are not bundled: the app downloads them in-app
# into ~/.local/share/harbour-coachman/voices/. Every Piper voice shares this one
# tokens.txt and espeak-ng-data, so only the model is per-voice.

echo "$stamp" > "$dir/.coachman-stamp"
echo "fetch-piper: done -> $dir"
