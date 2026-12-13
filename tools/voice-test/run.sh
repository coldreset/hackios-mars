#!/bin/bash
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
B=$ROOT/xnu-deps/build/voice-test
mkdir -p "$B/inc/sys"
cp "$ROOT/xnu/files/bsd/sys/hakios.qrtr.h" "$ROOT/xnu/files/bsd/sys/hakios.voice.h" "$B/inc/sys/"
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$HERE/shim" -I"$B/inc" \
	-o "$B/test" "$HERE/test_voice.c" "$ROOT/drivers/modem/hakios.voice.c"
"$B/test"
