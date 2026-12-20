#!/usr/bin/env bash
# Host-only checks for the dependency-free driver policy headers. These do not
# exercise kernel concurrency, the DSP, or a microphone.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
B=${AUDIO_TEST_BUILD:-"$ROOT/xnu-deps/build/audio-test"}
mkdir -p "$B"
for name in test_mic_ring test_mic_wire test_sound_shared; do
    ${CC:-cc} -std=c11 -O1 -g -Wall -Wextra -Werror \
        -fsanitize=address,undefined -fno-sanitize-recover=all \
        -I"$ROOT/drivers/audio" -o "$B/$name" "$HERE/$name.c"
    "$B/$name"
done
