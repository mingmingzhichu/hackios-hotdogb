# hackios-hotdogb

把 [HakiOS](https://github.com/HeliumStudio-Dev/hackios-xnu-kernel)（XNU 内核 + 未修改的 iOS 16.5 用户空间，跑在内存里、不写闪存）移植到 **OnePlus 7T（hotdogb，SM8150-AC）**。

本仓库只放**移植层**：设备包、设备配置、从本机固件生成内存图的工具、以及内核侧的驱动补丁。HakiOS 本体（XNU 源码、loader、userland 构建）不在这里复制。

> 参照物是 HakiOS 的 `raphael-bringup` 分支（Redmi K20 Pro = SM8150），不是 `ios-guacamole`（那是另一套自写 shim，不走 UEFI 链）。

## 当前状态

| 阶段 | 状态 |
|---|---|
| 硬件参数核对（GIC / timer / CPU / 帧缓存 / UEFI 固件区） | 完成，见 [docs/ANALYSIS.md](docs/ANALYSIS.md) |
| 从本机 `xbl.img` 解出 UEFI 平台配置 `uefiplat.cfg` | 完成，[tools/cfg-to-memmap.py](tools/cfg-to-memmap.py) 已能生成内存图 |
| 从本机 `xbl.img` 提取 DXE 驱动 | 完成，79 个 `.efi/.inf/.depex` + 44 个 RawFiles，`DXE.inc` 的 41 个引用零缺失 |
| `hotdogbPkg`（UEFI 设备包） | 完整，MemoryMapLib 由本机配置生成；`RAW.inc` 已按本机 44 个 RawFiles 重写 |
| UEFI 编译 | **通过**，`SILICIUM_UEFI.fd` 3.0 MB / 138 个 FFS / 48 个 PE 全过校验，出 `Mu-hotdogb.img`（1.3 MB） |
| XNU loader 平台描述 | 未做（`platform_hotdogb`，参数可从 raphael 直接沿用） |
| 触摸驱动 | 未做（Synaptics S3706A over I2C，raphael 是 Goodix over SPI） |
| 真机启动 | 未做 |

关键一步是 DXE 固件卷的压缩方式：XBL 里那段 `EFI_SECTION_GUID_DEFINED` 的 GUID `1D301FE9-BE79-4353-91C2-D23BC959AE0C` 是 **gzip**，不是 EDK2 的 LZMA，所以按 LZMA 一直解不开。换成 gzip 之后 9.67 MB 的固件卷、79 个驱动全部出来，**不用借小米 cepheus 的驱动集**。

## 为什么选 raphael 当参照

同一颗 SoC，四组关键值逐项对得上（明细和出处见 [docs/ANALYSIS.md](docs/ANALYSIS.md)）：

| 项 | raphael | hotdogb（本机实测） |
|---|---|---|
| GIC | `0x17A00000` / `0x17A60000` | 相同 |
| 定时器虚拟 PPI | `<1 3 f08>` → `gic_timer_irq=19` | 相同 |
| CPU | 8 核，4×`0x400` + 4×`0x6cc` | 相同 |
| 帧缓存 | `0x9C000000` | `cont_splash_region` = `0x9C000000 + 0x2400000` |
| UEFI 固件区 | `0x9FC00000`，3 MB | xbl.img ELF 段 `0x9FC00000`，`0x240000` |

差异集中在三处：触摸（Synaptics vs Goodix）、面板（sofef03f 1080×2400 DSC）、按键与调频表。

## 目录

```
devices/hotdogb/
  device.conf                地址与启动参数（每个值都标了出处）
  uefi/
    files/Platforms/OnePlus/hotdogbPkg/    Mu-Silicium 设备包
      Library/MemoryMapLib/MemoryMapLib.c  由本机 uefiplat.cfg 生成
    files/Resources/Configs/hotdogb.toml   FD 基址与 boot.img 格式
tools/
  cfg-to-memmap.py            uefiplat.cfg → MemoryMapLib.c
docs/
  ANALYSIS.md                 硬件对照与取证过程
```

## 环境准备（在 HakiOS 树里叠加）

```sh
git clone -b raphael-bringup https://github.com/HeliumStudio-Dev/hackios-xnu-kernel.git hakios
cd hakios

# 1. 设备目录
cp -r ../hackios-hotdogb/devices/hotdogb devices/hotdogb

# 2. UEFI 设备包（Mu-Silicium 树里）
devices/hotdogb/uefi/apply.sh          # clone Mu-Silicium 到固定提交并打补丁
cp -r devices/hotdogb/uefi/files/. Mu-Silicium/

# 3. 本机固件：xbl.img / boot.img 不进仓库，放本地
cp /path/to/xbl.img out/hotdogb/firmware/xbl.img
python3 tools/extract-hotdogb-uefi.py  # 生成 Mu-Silicium/Binaries/hotdogb
python3 tools/extract-dtb.py /path/to/stock-boot.img Mu-Silicium/Resources/DTBs/hotdogb.dtb

# 4. 编译
cd Mu-Silicium && python3 build_uefi.py -d hotdogb -r DEBUG
```

## 让它在 Linux 上编译通过要动的四处

从 raphael 抄过来的设备包直接塞进 Mu-Silicium 会卡在四个地方，全部是「Windows 上能过、Linux 上过不去」或者「本机固件和 raphael 不一样」：

1. **`RAW.inc` 引用了 raphael 的文件**。原文件列了 38 个 RawFiles，其中 16 个（`BATTERY.PROVISION1/2`、`NVT./SUNWODA.` 变体、7 张 raphael 面板 XML）本机固件里根本没有，而本机多出来的 22 个（7T 的 sofef03f 系列面板、开机图、`BDS_Menu.cfg`）没人引用。现按 `Binaries/hotdogb/RawFiles` 实际 44 个文件重写：27 个面板放进 `USE_CUSTOM_DISPLAY_DRIVER == 1` 分支，17 个配置/图片无条件。能对上名字的 22 个沿用原 GUID，其余用 `uuid5` 派生，重跑结果稳定。
2. **位图过不了 EDK2 的检查**。7 张 4bpp/8bpp 索引位图被 `Bmp Image Encoding Check` 判失败（它只认 24bpp 未压缩），用 PIL 转成 24bpp RGB，原件留成 `*.bmp.orig`。
3. **`BootManagerLib.inf` 少了 `XnuLoader.c`**。rapheal 的补丁只改了 `[Sources]`，文件本身没进 diff。这份 `XnuLoader.c/.h` 现在放在 `uefi/files/Silicon/Silicium/SiliciumPkg/Library/BootManagerLib/`。
4. **`Mu-Basetools` / `OneCrypto` 下不下来**。Mu 的 ext_dep 走 GitHub Release，国内基本拉不动；`mu_nasm` 走 Azure feed 且需要 mono。前者把 `basetoolsbin_ext_dep.yaml` 和 `OneCrypto_ext_dep.json` 的 `source` 指到 `file://` 本地文件即可（sha256 对得上，SDE 照常解包），后者 `apt install mono-complete`。

另外 `Mu_Basecore` 有 6 个嵌套子模块，漏了会在 `MdePkg.dec(33)` 报 `MipiSysTLib/mipisyst` 不存在。

## 关于 dtbo 和清数据

**不用刷空 dtbo，也不用清数据。** `fastboot boot` 全程不碰 `dtbo` 分区：ABL 只按 boot header 把 kernel / ramdisk 摆进 RAM，BootShim 再把 UEFI FD 拷到 `0x9FC00000`。`hotdogb.toml` 里的 `append_dtb = true` 只是把一份 DTB 挂在 kernel 后面让 ABL 安心，UEFI 自己不看它（硬件信息来自运行时生成的 ACPI 表）。

反过来，清空 `dtbo` 在 hotdogb 上有风险：它是独立分区、ABL 启动时会校验，清零容易把机器踢回 fastboot/`900e`。要恢复还得多刷一次原厂镜像。

## 数据来源与边界

- `FD_BASE` / `FD_SIZE`：本机 `xbl.img` 的 ELF 段表（`vaddr=0x9FC00000, filesz=0x240000`）。
- `FB_BASE`：本机原厂 `boot_a.img` 里 DTB 的 `reserved-memory/cont_splash_region`。
- 内存图：本机 `xbl.img` 里 `uefiplat.cfg` 的 `[MemoryMap]` 与 `[RegisterMap]`，由工具转成 C 表。
- **不含任何 Apple 文件**（内核、用户空间、镜像都由使用者用 iOS IPSW 自行构建）。
- **不含任何厂商固件**（GPU/WiFi/音频/调制解调器固件从使用者自己的手机里拉）。
