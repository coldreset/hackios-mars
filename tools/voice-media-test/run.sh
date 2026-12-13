#!/bin/bash
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
B="$ROOT/xnu-deps/build/voice-media-test"
mkdir -p "$B"
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$ROOT/drivers/audio" \
    -o "$B/test" "$HERE/test_voice_media.c"
"$B/test"
