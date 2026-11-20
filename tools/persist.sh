#!/bin/bash
#
# persist.sh — put one HakiOS image into the phone's own storage so it starts without the host.
#
# The mechanism is Skyward's (https://github.com/kirklin/skyward, "How dual boot works"), adapted to this
# phone: on mars `super` is a virtual A/B device with every `_b` extent empty and `/data` is file-encrypted,
# so the room a second system can really use is the **unused slot's boot partition** (`boot_b`, 192 MiB) and
# the switch is "rewrite only the boot of the slot that starts next".  Stage one is smaller than that and
# already enough to be useful: the U-Boot image that `xl enter` sends over USB carries the kernel and the APFS
# root inside itself, so flashing it into `boot_a` makes the phone start HakiOS on its own, and the stock
# image kept by `save` puts Android back.
#
# see docs/persist-mars.md for the measured facts and the second stage.
#
set -u
cd "$(dirname "$0")/.." || exit 1
export DEVICE=mars
OUT=out
JOURNAL=$OUT/persist.journal
mkdir -p "$OUT"

say() { printf '%s\n' "$*"; }
die() { printf 'persist: %s\n' "$*" >&2; exit 1; }

part_size() {                       # bytes of a GPT partition, read on the phone
	local size
	size=$(adb shell su -c "blockdev --getsize64 /dev/block/by-name/$1" 2>/dev/null | tr -d '')
	case $size in
	'' | *[!0-9]*)              # no Android to ask: fastboot knows the size too
		size=$(fastboot getvar "partition-size:$1" 2>&1 | sed -n 's/^partition-size:[a-z0-9_]*: *//p' | tr -d '')
		case $size in
		0[xX]*) size=$(( size )) ;;   # fastboot answers 0xC000000, not a number of bytes
		'' | *[!0-9]*) size=0 ;;
		esac
		;;
	esac
	printf '%s' "$size"
}

save() {
	local image=$OUT/boot_a.stock.img
	if [ -s "$image" ]; then
		say "already saved: $image ($(stat -c %s "$image") bytes, sha256 $(sha256sum "$image" | cut -c1-16)…)"
		return 0
	fi
	say "reading boot_a off the phone"
	adb exec-out su -c 'dd if=/dev/block/by-name/boot_a' > "$image" || die "could not read boot_a"
	[ -s "$image" ] || die "boot_a came back empty (the debug shell translates the stream; use a raw read)"
	local now; now=$(part_size boot_a)
	local got; got=$(stat -c %s "$image")
	[ "$now" = "$got" ] || say "note: read $got bytes, the partition is $now"
	say "saved $image  sha256 $(sha256sum "$image" | cut -d' ' -f1)"
	printf 'saved boot_a %s %s\n' "$(date -Is)" "$(sha256sum "$image" | cut -d' ' -f1)" >> "$JOURNAL"
}

install() {
	local root=${1:-userland/root.apfs}
	local payload=out/persist-payload.bin image=out/persist-boot.img
	# loader_return_after=0 means "never hand back", and then the loader feeds the
	# hypervisor watchdog only for its own 60 s; hv_wdt_pet=1 has the kernel feed it.
	local cmdline=${PERSIST_CMDLINE:-cpus=8 rd=md0 loader_return_after=0 hv_wdt_pet=1 sb_delay=8 -v hakiospcie_wifi=23 hakiospcie_runtime=1 hakiospcie_dma_verified=1 wifi_board_cap=0 wifi_mem_real=6}
	[ -s hakios-kernel ] || die "no hakios-kernel; build one first (make kernel)"
	[ -s xnuloader/loader.efi ] || die "no xnuloader/loader.efi; build with: make loader"
	[ -s "$root" ] || die "no root filesystem at $root"
	say "packing the payload (kernel + $root)"
	xnuloader/mkpayload.py -o "$payload" "kernel=hakios-kernel" "ramdisk=$root" --cmdline "$cmdline" >/dev/null \
		|| die "mkpayload failed"
	say "building the boot image (U-Boot + loader + payload)"
	tools/mkubootimg.py -d mars -l xnuloader/loader.efi -p "$payload" -o "$image" >/dev/null \
		|| die "mkubootimg failed"
	local room; room=$(part_size boot_a)
	local size; size=$(stat -c %s "$image")
	say "image $image $size bytes; boot_a holds $room"
	[ "$room" -ge "$size" ] || die "the image does not fit boot_a"
	save
	printf 'install start %s %s %s\n' "$(date -Is)" "$image" "$(sha256sum "$image" | cut -d' ' -f1)" >> "$JOURNAL"
	say "flashing boot_a"
	fastboot flash boot_a "$image" || die "flash failed; boot_a is unchanged or half written — run: persist.sh uninstall"
	printf 'install done %s\n' "$(date -Is)" >> "$JOURNAL"
	say "done: reboot and HakiOS starts by itself; persist.sh uninstall puts Android back"
}

uninstall() {
	local image=$OUT/boot_a.stock.img
	[ -s "$image" ] || die "no saved boot_a; nothing to restore"
	printf 'uninstall start %s\n' "$(date -Is)" >> "$JOURNAL"
	fastboot flash boot_a "$image" || die "restore failed; the saved image is $image"
	printf 'uninstall done %s\n' "$(date -Is)" >> "$JOURNAL"
	say "restored the stock boot_a from $image"
}

status() {
	local image=$OUT/boot_a.stock.img
	say "boot_a partition : $(part_size boot_a) bytes"
	say "saved stock boot : $( [ -s "$image" ] && echo "$(stat -c %s "$image") bytes, sha256 $(sha256sum "$image" | cut -c1-16)…" || echo none)"
	say "payload present  : $( [ -s usb-payload.bin ] && stat -c %s usb-payload.bin || echo none)"
	say "journal          :"
	sed 's/^/  /' "$JOURNAL" 2>/dev/null || say "  (empty)"
	xl state 2>/dev/null | sed 's/^/phone: /'
}

case ${1:-} in
save)      save ;;
install)   shift; install "$@" ;;
uninstall) uninstall ;;
status)    status ;;
*) say "usage: persist.sh save|install [payload]|uninstall|status"; exit 2 ;;
esac
