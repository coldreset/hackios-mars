#!/bin/bash
# The phone is plugged into the Windows host; WSL has no USB passthrough, so the Linux
# fastboot cannot see it at all. Hand every call to the Windows binary instead, and give
# it the file arguments as Windows paths ("/mnt/d/a.img" -> "D:\a.img").
#
# Install (once):  cp tools/wsl-fastboot-shim.sh /usr/local/bin/fastboot && chmod +x /usr/local/bin/fastboot
args=()
for a in "$@"; do
	case "$a" in
	/mnt/[a-z]/*)
		p=$(printf '%s' "$a" | sed -E 's|^/mnt/([a-z])/|\U\1:|; s|/|\\|g')
		args+=("$p")
		;;
	*) args+=("$a") ;;
	esac
done
exec /mnt/c/Qntool/fastboot.exe "${args[@]}"
