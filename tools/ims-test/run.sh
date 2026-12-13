#!/bin/bash
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
B=$ROOT/xnu-deps/build/ims-test
mkdir -p "$B"
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$ROOT/drivers/modem" \
	-o "$B/test" "$HERE/test_ims.c"
"$B/test"
