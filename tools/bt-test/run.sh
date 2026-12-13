#!/bin/bash
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
B=$ROOT/xnu-deps/build/bt-test
mkdir -p "$B"
ARGS=()
if [ -d /opt/hackios/fw-bt ]; then
	ARGS+=(/opt/hackios/fw-bt)
fi
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$ROOT/drivers/bluetooth" \
	-o "$B/test" "$HERE/test_bt.c"
"$B/test" "${ARGS[@]}"
