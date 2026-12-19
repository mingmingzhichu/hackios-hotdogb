# OnePlus 7T（hotdogb）

SM8150-AC，1080×2400，Synaptics S3706A。目标系统 **Darwin 27.2（24B119）/ XNU 12377**，RAM-only 启动（不写闪存）。
总览、CI 与当前进度见仓库根 [README.md](../../README.md)。

## 目录

```
device.conf                      地址与启动参数（每个值都标了出处）
hakios/                          板级包 board.dts / soc.dtsi + 内核/loader 补丁脚本（见根 README）
uefi/
  apply.sh                       Mu-Silicium@e51cd877…、递归子模块、覆盖层、解 dtb、RAW.inc
  board/device-tree.dtb.b64      本机设备树（gzip+base64，102,711 B）
  firmware/hotdogb/              本机 DXE 驱动 + RawFiles（285 文件，12 MB，原样）
  files/                         Mu-Silicium 覆盖层
    Platforms/OnePlus/hotdogbPkg/
      hotdogb.dsc/.fdf           模块表与固件卷布局（USE_CUSTOM_DISPLAY_DRIVER=0）
      Include/DXE.inc            驱动列表（PILDxe/GpiDxe/UFSDxe 等，原厂顺序）
      Include/APRIORI.inc        DXE 先启顺序
      Include/RAW.inc            CI 用 gen-raw-inc.py 重生成；覆盖层里只作底稿
      Library/MemoryMapLib/      内存图（见下）
      Library/ConfigurationMapLib/  Aloha 的 hotdogb 配置项
    Silicon/Silicium/SiliciumPkg/
      BootManagerLib/{BootManager.c,XnuLoader.c,.h}   BDS 进 XnuLoaderMain
      Sec/Sec.c                  PrePi 堆余量面包屑
    Mu_Basecore/.../DebugImageInfo.c   只在不在 MuPatches 里的这一份
    BootShim/{BootShim.S,Makefile}     FD + XNUP payload 搬运（PAYLOAD_BASE=0xEF000000）
```

## 内存图（`Library/MemoryMapLib/MemoryMapLib.c`）

底表来自 Project Aloha 的 hotdogb（DXE 堆 `0xC0000000`+752 MB，避开 SEC PrePi 堆；`XNU Payload` `0xEF000000`+80 MB 是 BootShim
的落点），并在本机做了两处关键调整：

1. **`RAM Partition` 合并为单条**：`0xF4000000 .. 0x280000000`（`0x18C000000`，6312 MB）一个 `Conv` 描述符。
   原表是 1 GB（`0x140000000`）加 RamPartitionDxe 后来补的两段（`0xF4000000`+1216 MB、`0x180000000`+4096 MB），相邻但
   DxeCore 保持为三个 memory-map entry，而 `AllocateAddress` 不能跨 entry（`CoreConvertPagesEx: covers multiple entries`），
   loader 只能拿到 4 GB。合并成一段后 loader 一次申请 6.19 GiB（内核 `memory 6335 MB`）。
2. 其余保留不动：`Kernel`/`HLOS`/SMEM/QTEE/TZApps/PIL_REGION/Display Reserved/TGCM/UEFI FD 0x9FC00000 等；
   `0x280000000` 以上的 MLVM 留给 RamPartitionDxe。

`uefiplat.cfg`（GUID DDE58710-41CD-4306-DBFB-3FA90BB1D2DD）作为 RawFile 必须在 FV 里：UFSDxe/HALIOMMUDxe/PILDxe/GpiDxe
从它读平台配置；没有它 UFS attach 失败，PILDxe/GpiDxe 会 panic（旧版本因此把它们关掉，`uefiplat.cfg` 进 FV 后已恢复启用）。
初版内存图可用 `tools/cfg-to-memmap.py` 从 `xbl.img` 的 `uefiplat.cfg`（偏移 `0xC8000`）重新生成，但现在以覆盖层里的手改版本为准。

## 构建

全部由 CI 完成（根 README 的 "CI" 节）：

- `.github/workflows/build-uefi.yml` → `uefi-hotdogb-{DEBUG,RELEASE}.zip`（含 `SILICIUM_UEFI.fd`、`BootShim.bin`、`Mu-hotdogb-*.img`）。
- `.github/workflows/build-kernel.yml` → `hotdogb-kernel`、`hotdogb-loader`、`hotdogb-payload`、`hotdogb-inject-libs`、`hotdogb-smallimage`。

手动复现 UEFI（Linux/macOS）：

```sh
devices/hotdogb/uefi/apply.sh /path/Mu-Silicium      # clone/checkout + overlay + dtb
cp -a devices/hotdogb/uefi/firmware/hotdogb /path/Mu-Silicium/Binaries/hotdogb
python3 tools/gen-raw-inc.py /path/Mu-Silicium
( cd /path/Mu-Silicium && python3 build_uefi.py -d hotdogb -r DEBUG )
```

`BootShim` 注意点：`build_uefi.py` 会删掉 `BootShim.bin` 后用 `make REQUIRES_KERNEL_HEADER=1 FD_BASE=… FD_SIZE=…` 重编，
覆盖层里的 `BootShim/Makefile` 默认 `PAYLOAD_BASE ?= 0xEF000000`，否则 XNUP payload 不会被拷到 `0xEF000000`
（`apply.sh` 断言 `movz w3, #0x4E58` 检查指令来防止这一点）。正确 shim 为 176 字节，sha256
`83408ba4fa6bb6f6f6f2bf8ff912ed3c04242128de557c0561f3f7b393f833b8`。

## 上机镜像（本地 `test/`，不在仓库）

| 部件 | 说明 |
|---|---|
| `mini8.img` | boot v2 / page 4096 / dtb 独立段；`gzip(shim 176B + SILICIUM_UEFI.fd 3MB + xnurda.payload)` |
| `xnurda.payload` | `mkpayload.py`：kernel、ramdisk=`m1s9.apfs`、identity、loader.efi、cmdline、usb/checkpoint |
| `m1s9.apfs`（md1） | 小镜像 4 MB：stage0/init/child、24B119 注入库、HakiosAudio.driver、inject.conf、var.skel、etc |
| `min34.apfs`（md0） | 系统镜像 ≈4.60 GB：上游 `mkimage26.py --prune` 树（`tree-mk2`）经 `mkapfs.py -z` 打包 |
| `down/k4/mach.development.bcm2837` | CI 内核（`build-kernel.yml`） |

启动：`fastboot boot mini8.img` → loader 出现为 `xnuloader` → `oem ramdisk` + `stage md0`（>4 GiB−1 分 3.5 GiB 片，
第二片用 `oem ramdisk append`）→ `oem run 0` → `oem log` + `get_staged lx.txt`。

## 与 raphael 的差别

GIC（`0x17A00000`/`0x17A60000`）、定时器虚拟 PPI（`<1 3 f08>` → `gic_timer_irq=19`）、CPU 拓扑（4×0x400 + 4×0x6cc）、
帧缓存（`0x9C000000`+36 MB）、UEFI FD 区（`0x9FC00000`/3 MB）与 raphael 一致；不同的主要是触摸（Synaptics S3706A over I2C，
raphael 是 Goodix over SPI）、面板 XML（sofef03f 1080×2400 DSC）、按键与调频表，以及本机的内存图/固件细节。
