#!/usr/bin/env python3
"""从本机 stock boot.img 里抽出设备 DTB，给 build_uefi.py 用。

Mu-Silicium 的镜像生成步骤要求 `Resources/DTBs/<device>.dtb` 存在，它会把这份
DTB 追加在 gzip 过的 UEFI FD 后面。UEFI 自己并不解析它（硬件信息来自 ACPI 表），
但 ABL 对 boot 镜像的形态有预期，所以最好放真机自己的 DTB。

OnePlus 的 boot 镜像有个坑：header v2 的 dtb_size 字段是 0，DTB 只是紧跟在
ramdisk 后面、没有声明长度。所以这里不信任 header，而是按 page 对齐算出 DTB
起点，再用 DTB 自己的 totalsize 截断。

用法:
    python3 tools/extract-dtb.py boot-orig-dtb.img out/hotdogb.dtb
"""

import struct
import sys
from pathlib import Path

DTB_MAGIC = b"\xd0\x0d\xfe\xed"


def extract(boot_img: Path, out_path: Path) -> int:
    raw = boot_img.read_bytes()
    if raw[:8] != b"ANDROID!":
        raise SystemExit(f"{boot_img} 不是 Android boot 镜像（magic 不符）")

    kernel_size, = struct.unpack_from("<I", raw, 8)
    ramdisk_size, = struct.unpack_from("<I", raw, 16)
    second_size, = struct.unpack_from("<I", raw, 24)
    page_size, = struct.unpack_from("<I", raw, 36)
    header_version, = struct.unpack_from("<I", raw, 40)

    def pages(n: int) -> int:
        return (n + page_size - 1) // page_size * page_size

    # kernel 与 ramdisk 都是 page 对齐放置的，second 也在中间时同样占位
    offset = page_size + pages(kernel_size) + pages(ramdisk_size)
    if offset + 8 > len(raw) or raw[offset:offset + 4] != DTB_MAGIC:
        # header v2 明写了 dtb 长度的情况，按声明取
        if header_version >= 2:
            dtb_size, dtb_addr = struct.unpack_from("<IQ", raw, 1624)
            if dtb_size and raw[offset:offset + 4] == DTB_MAGIC:
                blob = raw[offset:offset + dtb_size]
                out_path.parent.mkdir(parents=True, exist_ok=True)
                out_path.write_bytes(blob)
                return len(blob)
        raise SystemExit(f"在 0x{offset:x} 没找到 DTB magic，镜像布局和预期不同")

    total_size, = struct.unpack_from(">I", raw, offset + 4)
    blob = raw[offset:offset + total_size]
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(blob)
    return len(blob)


def main() -> None:
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    src, dst = Path(sys.argv[1]), Path(sys.argv[2])
    size = extract(src, dst)
    print(f"{dst}: {size} 字节")


if __name__ == "__main__":
    main()
