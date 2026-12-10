# OnePlus 7T（hotdogb）

SM8150-AC，1080×2400，Synaptics S3706A。目标系统 iOS 16.5 / XNU 8796。

## 目录

```
device.conf            地址与启动参数，每个值在注释里标了出处
uefi/files/Platforms/OnePlus/hotdogbPkg/
                       Mu-Silicium 设备包
  DeviceBuild.py       包搜索路径与 ACPI 范围
  hotdogb.dsc/.fdf     模块表与固件卷布局
  Include/DXE.inc      驱动列表（引用 Binaries/hotdogb/…）
  Include/RAW.inc      面板 XML（还是 raphael 的，待换成 sofef03f）
  Library/MemoryMapLib 内存图，由本机 uefiplat.cfg 生成
uefi/files/Resources/Configs/hotdogb.toml
                       FD 基址 0x9FC00000 / 0x300000，boot.img header v1
```

## 构建顺序

```sh
# 在 HakiOS 树根目录
export UEFI_TARGET=hotdogb
export FD_BASE=0x9FC00000 FD_SIZE=0x300000 PAYLOAD_BASE=0xF0000000

devices/hotdogb/uefi/apply.sh                 # Mu-Silicium + 本仓库的补丁
cp -r devices/hotdogb/uefi/files/. Mu-Silicium/
python3 tools/extract-hotdogb-uefi.py         # Binaries/hotdogb（需要本机 xbl.img）
( cd Mu-Silicium && python3 build_uefi.py -d hotdogb -r DEBUG )

xnuloader/build.sh                            # 带 platform_hotdogb
mkxnuimg.py -o out/hotdogb/boot.img
```

## 内存图怎么来的

`Library/MemoryMapLib/MemoryMapLib.c` 不要手改，改 `tools/cfg-to-memmap.py` 或它的输入：

```sh
python3 tools/cfg-to-memmap.py out/hotdogb/firmware/uefiplat.cfg --wrap \
    > devices/hotdogb/uefi/files/Platforms/OnePlus/hotdogbPkg/Library/MemoryMapLib/MemoryMapLib.c
```

`uefiplat.cfg` 从本机 `xbl.img` 里那段 FREEFORM 文件取（偏移 `0xC8000`，见 `docs/ANALYSIS.md`）。

## 与 raphael 的差别

只有三处要另写：触摸（`hk_synaptics.c`）、面板 XML（sofef03f）、按键与调频表。GIC、定时器、CPU 拓扑、帧缓存地址、UEFI FD 窗口全部一致，所以 `platform_hotdogb` 可以直接照抄 `platform_raphael`。
