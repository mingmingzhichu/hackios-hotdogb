# hackios-hotdogb

把 [HakiOS](https://github.com/oosexgang/hakios-xnu-kernel)（XNU 内核 + 未修改的 iOS 16.5 用户空间，跑在内存里、不写闪存）移植到 **OnePlus 7T（hotdogb，SM8150-AC）**。

本仓库只放**移植层**：设备包、设备配置、从本机固件生成内存图的工具、以及内核侧的驱动补丁。HakiOS 本体（XNU 源码、loader、userland 构建）不在这里复制。

> 上游默认分支是 `common`（Darwin 26/27 + Arcturus），板级包走 `tools/boards.py`。参照物是 `raphael`（Redmi K20 Pro = SM8150）。老一代 `main` 分支的 `xnuloader/` 不用。

## 当前状态

| 阶段 | 状态 |
|---|---|
| 硬件参数核对（GIC / timer / CPU / 帧缓存 / UEFI 固件区） | 完成，见 [docs/ANALYSIS.md](docs/ANALYSIS.md) |
| 从本机 `xbl.img` 解出 UEFI 平台配置 `uefiplat.cfg` | 完成，[tools/cfg-to-memmap.py](tools/cfg-to-memmap.py) 已能生成内存图 |
| 从本机 `xbl.img` 提取 DXE 驱动 | 完成，79 个 `.efi/.inf/.depex` + 44 个 RawFiles，`DXE.inc` 的 41 个引用零缺失 |
| `hotdogbPkg`（UEFI 设备包） | 完整，MemoryMapLib 由本机配置生成；`RAW.inc` 已按本机 44 个 RawFiles 重写 |
| UEFI 编译 | **通过**，`SILICIUM_UEFI.fd` 3.0 MB，DEBUG 138 个 FFS |
| DXE 内存图 | **换成 Project Aloha 的 hotdogb 表**：DXE 堆挪到 `0xC0000000` + 2 GB，和 SEC 的 PrePi 堆分家 |
| 启动链 | **通过**：header v2 / page 4096 / dtb 独立成段，ABL 收下镜像并交出控制权 |
| 板级包 | **完成**，`arch/arm64/boot/dts/hotdogb/`，`boards.py doctor` 前三步全绿 |
| XNU loader | 已编出并塞进 payload；DXE 仍卡在驱动加载（见下） |
| 触摸驱动 | 未做（Synaptics S3706A over I2C，raphael 是 Goodix over SPI） |
| 真机启动 | 部分：UEFI 上屏、报 DXE 断言；loader 还没跑到 |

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
  device.conf                 地址与启动参数（每个值都标了出处）
  uefi/
    apply.sh                  固定 Mu-Silicium 提交、递归子模块、覆盖设备包、解码 dtb、重生成 RAW.inc
    board/device-tree.dtb.b64 本机设备树（gzip+base64，102,711 B 原文）
    files/Platforms/OnePlus/hotdogbPkg/
      hotdogb.dsc             含 PcdDebugPropertyMask 0x02、SMBIOS 身份、1080x2400
      Library/MemoryMapLib/MemoryMapLib.c   Aloha 的 hotdogb 内存图
      Include/RAW.inc         按本机 44 个 RawFiles 生成
    files/Silicon/Silicium/SiliciumPkg/
      Sec/Sec.c               解压 FV 前后各打一行 PrePi 堆余量
      Library/BootManagerLib/XnuLoader.c/.h
    files/Mu_Basecore/MdeModulePkg/Core/Dxe/Misc/DebugImageInfo.c   跳过 4 MB 调试表
tools/
  cfg-to-memmap.py            uefiplat.cfg → MemoryMapLib.c
  extract-hotdogb-uefi.py     xbl.img → Binaries/hotdogb（DXE + RawFiles）
  extract-dtb.py              stock boot.img → device-tree.dtb
  gen-raw-inc.py              按 Binaries 实际文件重写 RAW.inc
  pack-bootimg.py             FD → boot.img（v2 / 4096 / dtb 声明）
.github/workflows/build-uefi.yml   ubuntu-24.04 上的 DEBUG+RELEASE 构建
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

## 关于 dtbo：为什么这里得清空

`fastboot boot` 不写 `dtbo` 分区，但它**读**。ABL 按 boot image 的 header 版本决定走哪条路：

| header | ABL 怎么对待 dtb |
|---|---|
| v0 / v1 | header 里没有 dtb 字段，树只能挂在 kernel 后面，ABL 不拿它做 base + overlay 合成 |
| v2 | 从 header 读 `dtb_size` / `dtb_addr`，拿它当 base，再去 `dtbo` 分区找 overlay 合成（`QcomModulePkg/Library/BootLib/LocateDeviceTree.c`） |

我们用 v2 把树塞进镜像，ABL 就开始合成。合成不成功它不交出控制权——`fastboot boot` 照样回 `OKAY`，机器停在 fastboot，这就是「卡 fb」。把 `dtbo` 清空之后 ABL 跳过合成、直接用镜像里的树，UEFI 立刻起来。

**不是 board-id 的问题**：本机 dtb 与 `dtbo` 里那 16 个 entry 的 `qcom,board-id` 全是 `<0x08 0x00>`、`qcom,msm-id` 全是 `<0x153 0x20000>`，id 完全一致，失败发生在合成阶段而不是匹配阶段。

**Project Aloha 的 hotdogb 为什么不用清**：他们的镜像根本不让 ABL 走这条路。`build_cfg/sm8150.json` 里是 `header_version: 0`、`pagesize: 4096`，`PythonLibs/PostBuild.py` 对 `header_version < 2` 把 dtb 直接追在 gzip 后的 kernel 尾巴上，header 里一个字都不写。他们的树是 `DeviceTreeBlob/Android/android-hotdogb.dtb`，**727,947 B**——完整合并过的树，不是 102 KB 的 base。v0 下 ABL 不做合成，`dtbo` 分区内容与启动无关，出厂 dtbo 留着也能起。

所以不是「Aloha 有特权」，是他们的部署路径不同。为此在这台机器上把能换的都换了一遍，**全程保留原厂 dtbo**，都是 `fastboot boot`：

| 镜像 | 结果 |
|---|---|
| header v0 + 本机 102 KB 树（挂在 gzip 后） | `Failed to load/authenticate boot image: Load Error`，ABL 直接拒 |
| header v1 + page 4096 + 102 KB 树（追加不声明） | `Booting OKAY`，然后停在 fastboot |
| header v2 + page 4096 + 102 KB 树 | 同上 |
| header v2 + dtbo 的 entry00（326 KB overlay）当 base | 同上 |
| header v2 + Project Aloha 原版 `android-hotdogb.dtb`（727 KB，带 `__symbols__`） | 同上 |
| header v2 + 102 KB 树，**dtbo 清空** | 启动 |

也就是说，**这台 ABL 在 `fastboot boot` 下只要 `dtbo` 分区非空就不放行**，与树的内容、header 版本、页大小都无关——连 Aloha 自己那棵树塞进去也一样停住。所以「Aloha 不用清 dtbo」的原因不在镜像里，而在启动路径：Surface Duo 的 ABL 不走 OnePlus 这套校验，或者他们是 `fastboot flash boot` 写进分区后正常引导，而不是 `fastboot boot`。

结论：在本机当前的启动方式下，**清空 `dtbo` 是必要条件，不是可选项**。

- 分区内容不会被写（`fastboot boot` 只走 RAM），不用备份来备份去
- 原厂 `dtbo.img` 留着，随时能刷回去；`fastboot flash dtbo dtbo.img` 就恢复

## 数据来源与边界

- `FD_BASE` / `FD_SIZE`：本机 `xbl.img` 的 ELF 段表（`vaddr=0x9FC00000, filesz=0x240000`）。
- `FB_BASE`：本机原厂 `boot_a.img` 里 DTB 的 `reserved-memory/cont_splash_region`。
- 内存图：本机 `xbl.img` 里 `uefiplat.cfg` 的 `[MemoryMap]` 与 `[RegisterMap]`，由工具转成 C 表。
- **不含任何 Apple 文件**（内核、用户空间、镜像都由使用者用 iOS IPSW 自行构建）。
- **不含任何厂商固件**（GPU/WiFi/音频/调制解调器固件从使用者自己的手机里拉）。

## 启动链的两个硬要求

上游 `arch/arm64/boot/mkboot.py` 默认 `header v1`、`PAGE = 2048`，并且把 dtb **追加在 gzip 流后面、header 里 `dtb_size` 写 0**。这三条在 hotdogb 上都会掉回 fastboot：

| 项 | 上游默认 | 本机需要 |
|---|---|---|
| header | v1 | **v2**（ABL 只认 v2 里声明的 dtb） |
| page | 2048 | **4096** |
| dtb | 追加、不声明 | **独立页对齐段 + `dtb_size` / `dtb_addr`** |

板级包里写明，打包工具照着做：

```
uefi {
    fd-base = <0x9FC00000>;
    fd-size = <0x300000>;
    header-version = <2>;
    page-size = <4096>;
};

loader {
    fb-base = <0x9c000000>;   // MemoryMapLib 的 Display Reserved，与 raphael 相同
};
```

`tools/pack-bootimg.py` 是同一件事的独立实现（CI 用）：同样的布局，`page=4096`、`header_size=1660`、`dtb_size=102711`、`dtb_addr=0x11F00000`，不带 payload 时 1,241,088 B。

它还会校验 `BootShim.bin` 头里声明的落址是否为 `0x9FC00000` / `0x300000`。Mu-Silicium 自带的那份是给它自己的内存图编的、而且没有 kernel header，直接用会把 FD 摆错地方——`apply.sh` 因此现场编译 shim，`pack-bootimg.py` 认不上就直接报错，不产出坏镜像。

## DXE 卡在哪

换过内存图之后仍然报：

```
AllocatePoolPages: failed to allocate pages
Driver <guid> was discovered but not loaded!!
ASSERT_EFI_ERROR (Status = Not Found)
```

已经做的两件事：`PcdDebugPropertyMask = 0x02`（断言只打印，不 `CpuDeadLoop`）、`DebugImageInfo.c` 跳过 4 MB 对齐的 `EFI_SYSTEM_TABLE_POINTER`。下一步是把 Project Aloha 的 `PatchedBinaries/` 与 `DeviceTreeBlob/` 搬过来对照——他们那份 Qcom 二进制是跑得起来的。


## 板级包与上游补丁

`devices/hotdogb/hakios/` 是 HakiOS 的板级描述（`board.dts` + `soc.dtsi`），拷进树的 `arch/arm64/boot/dts/hotdogb/` 即可。上游 `.gitignore` 把 `arch/arm64/boot/dts/*/` 整个忽略，因为那是 `tools/boards.py` 的输出位置，所以数据放在本仓库：

```sh
mkdir -p hakios/arch/arm64/boot/dts/hotdogb
cp devices/hotdogb/hakios/board.dts devices/hotdogb/hakios/soc.dtsi \
   hakios/arch/arm64/boot/dts/hotdogb/
cd hakios && python3 tools/boards.py check     # 3 boards, 3 SoCs: ok
```

`patches/hakios/0001-boot-image-v2-page-4096.patch` 是对上游的三处改动，`-p1` 打在 HakiOS 根：

- `arch/arm64/boot/mkboot.py` —— 页大小从 `uefi { }` 读（默认仍是 2048）；header v2 时 dtb 独立成段并写进 `dtb_size` / `dtb_addr`
- `tools/boards.py` —— `uefi { }` 接受 `page-size`，`doctor` 打印 header 版本与页大小
- `arch/arm64/boot/src/console.c` —— 横幅显示本机机型，而不是 `POCO X5 Pro`

```sh
cd hakios && git apply ../hackios-hotdogb/patches/hakios/0001-boot-image-v2-page-4096.patch
```
