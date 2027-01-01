#!/usr/bin/env bash
# Apply the hotdogb device package onto a hakios-xnu-kernel checkout.
#
#   tools/apply-device-patches.sh [hakios-tree] [device-dir]
#
# Defaults: ./hakios and ./devices/hotdogb relative to this repo.
# Patches are applied in the order of devices/hotdogb/hakios/patches.list. The first
# one that does not apply stops the run and names the patch (and the upstream commit),
# so an upstream update can be triaged without reading a whole build log.
set -euo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
tree=${1:-$here/hakios}
device=${2:-$here/devices/hotdogb}
[ -d "$tree" ] || { echo "::error::no hakios tree at $tree" >&2; exit 2; }
tree=$(cd "$tree" && pwd)
[ -d "$device" ] || { echo "::error::no device dir at $device" >&2; exit 2; }
device=$(cd "$device" && pwd)
hakios="$device/hakios"
list="$hakios/patches.list"
[ -f "$list" ] || { echo "::error::missing $list" >&2; exit 2; }

# New files the patches expect to exist before patching.
mkdir -p "$tree/kernel/lx" "$tree/tools" "$tree/drivers/board"
cp -a "$hakios/wcn3990/kernel/lx/ath10k-port" "$tree/kernel/lx/"
cp "$hakios/wcn3990/tools/mk-ath10k.py" "$tree/tools/"
chmod +x "$tree/tools/mk-ath10k.py"
cp "$hakios/touch/synaptics.c" "$tree/drivers/board/"

entries() {
	sed -e 's/#.*//' -e 's/[[:space:]]//g' "$list" | grep -v '^$' || true
}

total=$(entries | wc -l | tr -d ' ')
head_rev=$(git -C "$tree" rev-parse --short HEAD 2>/dev/null || echo "?")
echo "hakios tree $tree @ $head_rev, $total hotdogb patches"

n=0
while IFS= read -r patch; do
	[ -n "$patch" ] || continue
	n=$((n + 1))
	if ! git -C "$tree" apply --whitespace=nowarn "$hakios/$patch"; then
		echo "::error file=devices/hotdogb/hakios/$patch::patch $n of $total does not apply on hakios $head_rev"
		echo "FAILED [$n/$total] $patch (upstream $head_rev)" >&2
		echo "  earlier patches applied; rebase this patch on the new upstream, then rerun." >&2
		echo "  changed files it expects:" >&2
		grep -E '^\+\+\+ b/' "$hakios/$patch" | sed 's/^+++ b\//    /' >&2 || true
		exit 1
	fi
	printf 'applied [%2d/%d] %s\n' "$n" "$total" "$patch"
done < <(entries)

# The native WCN3990 stack (MPSS + WLFW + SNOC + station) replaces the old WiFi path in board/mpss.c
# and brings its own wcn3990_*.h headers. Copied after the patches: it supersedes the mpss.c the
# patch list above patched, and its headers satisfy this device's new WIFI_WCN3990 build.
mkdir -p "$tree/drivers/board" "$tree/include/board"
cp -a "$hakios/wcn3990/native/board/." "$tree/drivers/board/"
cp -a "$hakios/wcn3990/native/include/." "$tree/include/board/"

echo "ALL $total hotdogb patches applied to hakios @ $head_rev"
