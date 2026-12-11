# Vendor firmware for hotdogb (the OnePlus 7T)

`Mu-Silicium/Binaries/hotdogb` — the Qualcomm DXE drivers this board's UEFI needs
(`QcomPkg`: UFSDxe, HALIOMMUDxe, DALSYSDxe, …; `MdeModulePkg`; `RawFiles`: the
`uefiplat.cfg` and the firmware blobs it points at), 285 files, 12 MB.

It lives here because `Project-Silicium/Device-Binaries`, the submodule that
`apply.sh` clones, does not carry hotdogb — it has 80-odd other devices and the
submodule update leaves `Binaries/` without this board. The UEFI build then fails
in `gen-raw-inc` on a missing `RawFiles`, which reads like a broken submodule.

These are the phone's own firmware, taken from the device; they are not built here
and not modified. `.github/workflows/build-uefi.yml` copies the tree to
`Mu-Silicium/Binaries/hotdogb` before building and keeps the drivers out of the
source tree otherwise.
