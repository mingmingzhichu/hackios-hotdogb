# hackios-hotdogb

把 [HakiOS](https://github.com/oosexgang/hakios-xnu-kernel) 移植到 **OnePlus 7T（hotdogb，SM8150-AC）**：
XNU 12377（xnu-12377.121.6）+ Darwin 27.2（24B119）用户空间，全程在内存里运行，不写闪存。

本仓库是**移植层**：UEFI 设备包与覆盖层、内核/loader 补丁脚本、板级包（`arch/arm64/boot/dts/hotdogb`）、
两条 GitHub Actions 工作流，以及本机固件的取证文档。HakiOS 本体（XNU 源码、loader、userland 构建、
`mkimage26.py` 等）从上游 `oosexgang/hakios-xnu-kernel` 的 `common` 分支拉取，不在这里复制。

> 上游默认分支 `common`；老一代 `main` 分支的 `xnuloader/` 不用。参照的兄弟机型是 `raphael`
> （Redmi K20 Pro，同 SM8150），思路照它，地址和配置全部取自本机的 `xbl.img` / `boot_a.img`。

## 当前状态（2026-12-31）

| 阶段 | 状态 |
|---|---|
| 硬件取证（GIC / 定时器 / CPU 拓扑 / 帧缓存 / UEFI FD 区 / DTB） | 完成，见 [docs/ANALYSIS.md](docs/ANALYSIS.md) |
| UEFI 构建与启动（`build-uefi.yml`） | 通过：`SILICIUM_UEFI.fd` 3 MB；SimpleFbDxe 出 GOP；BDS → `XnuLoaderMain` → XNU payload |
| 内核 / loader / 注入库 / 小镜像（`build-kernel.yml`） | 通过：kernel、loader、`hotdogb-payload`、27 个 24B119 注入库、`stage0/init/child`（smallimage） |
| 内存窗口 | loader `choose_window()` 合并相邻空闲段 → **6.19 GiB 窗口**（`0xF4000000..0x280000000`），内核 `memSize 6335 MB`；镜像驻留区 5.31 GiB |
| 内核启动 | 通过：31 个 launchd boot task 全部通过，`Early boot complete`，`exec /sbin/launchd.darwin` |
| 用户空间 | 通过：完整 `--prune` 系统镜像（4.60 GB，分片上传）+ 小镜像（`/hakios`：注入库、`ArcturusEngine`）到 SpringBoard 桌面；Wi-Fi 4-way 握手后数据面（deauth reason 6）仍待解 |
| 图形 | Arcturus Engine（原生 Metal，GMEM）；90 Hz 面板切换可用（`panel: timing switched`、`CA_HEARTBEAT_RATE=90`）；显示扫描模型默认关闭、由 `refreshHz()` 定时 vsync（`display-scan-tear-opt.patch`），帧率 79–86 fps；scanout 直出低 4 GB 内存修复（`display-low-memory.patch`）构建验证中。已知问题：新分层图标（Health/Wallet/Settings/Games）发淡；每帧仍有约 11 ms CPU 合成拷贝（等 scanout 生效）；无 seed 时 warm-up 约 42 s（stage 缓存种子路线已放弃） |
| 硬件驱动 | 显示/背光、触摸（Synaptics S3706A）、按键、电池、热控（默认 90/82/100 °C）、cpufreq/ddr、ADSP/音频/扬声器、haptic、Wi-Fi（部分）、`adreno_dcvs=1`（已移植）；`cam`/`battmgr` 默认关 |

注：stage 缓存种子（`to_bench` / `cacheseed`）路线已放弃（2026-12-31，后续以固化系统镜像为目标），`to_bench` 已从 CI 小镜像构建中移除；今后 `/hakios` 下的自编程序若要由 launchd 启动，必须带 `CS_ADHOC` 签名（`.hk-adhocsign.py`），否则报 `unexpected exec of non-platform binary` 并 userspace panic（见 `.hk-a640/Documentation/darwin26-boot.md` 第 6 条）。

## CI

- **UEFI (hotdogb)** — `.github/workflows/build-uefi.yml`，ubuntu-24.04，DEBUG + RELEASE 双矩阵：
  `devices/hotdogb/uefi/apply.sh` 取 `Project-Silicium/Mu-Silicium@e51cd877…`、递归子模块、叠加
  `devices/hotdogb/uefi/files/`、解码 `board/device-tree.dtb.b64`；把仓库自带的本机固件
  `devices/hotdogb/uefi/firmware/hotdogb/`（285 个 DXE 驱动/RawFiles，12 MB）拷进 `Binaries/hotdogb`；
  `tools/gen-raw-inc.py` 按实际文件重生成 `RAW.inc`；`build_uefi.py -d hotdogb`；
  `tools/pack-bootimg.py` 打包（header v2 / page 4096 / dtb 独立声明）。
  产物 `uefi-hotdogb-{DEBUG,RELEASE}.zip`：`SILICIUM_UEFI.fd`、`BootShim.bin`、`Mu-hotdogb-*.img`、`RAW.inc`、日志。
- **build-kernel** — `.github/workflows/build-kernel.yml`，macOS-15（Xcode clang + iPhoneOS SDK + cctools ld64）：
  checkout **固定基线**（`devices/hotdogb/UPSTREAM` 里记的上游 sha，默认不用浮动的 `common`；手动触发时可用
  `upstream` 输入覆盖成 `common` 或别的 sha 试新上游）；`tools/apply-device-patches.sh` 按
  `devices/hotdogb/hakios/patches.list` 的顺序逐个 `git apply` 全部设备补丁（第一个打不上的会直接点名补丁和
  文件）；装入 `devices/hotdogb/hakios/{board.dts,soc.dtsi}` 并跑 `banner.py`；
  `kernel/assemble.sh` 组出 `$XNU_SRC` 后对 **组装树** 打内核补丁（`arch/arm64/kernel/*` 软链到 `osfmk/arm64/*`），
  对 loader 工作树打 loader 补丁；然后 `kernel/build.sh`、`arch/arm64/boot/build.sh`、`mkpayload.py`，
  再构建注入库（`darwin/userland/inj26.sh` + `fix-dylibs.py`）和小镜像程序（`init/{stage0,init,child}.c` + `lib/libmini`）。
  产物：`hotdogb-kernel`、`hotdogb-loader`、`hotdogb-payload`、`hotdogb-inject-libs`、`hotdogb-smallimage`。
- **check-upstream** — `.github/workflows/check-upstream.yml`，ubuntu-latest（不花 macOS 分钟），每天一次 + 改动
  `devices/hotdogb/hakios/**` 时自动跑：把同一套补丁打到上游 `common` 的最新提交上，只验证能不能干净 apply，
  不编译。红了就是“上游动了、某个补丁要 rebase”，失败的 job 日志里直接写着补丁名和它改哪些文件。

### 追上游的流程

1. 想跟进上游：把 `devices/hotdogb/UPSTREAM` 改成 `common` 的新 sha（或临时用 build-kernel 的 `upstream: common`
   触发一次，先看 check-upstream 的结果更省事）。
2. check-upstream 红了 → 日志里 `FAILED [n/14] <patch>` 和文件清单；按名字把对应 `devices/hotdogb/hakios/<patch>`
   重做一遍（补丁按功能拆分，顺序和说明在 `devices/hotdogb/hakios/patches.list`）。
3. 补丁都能干净打上后，把 UPSTREAM 更新并提交；`build-kernel` 固定基线构建，不会半路被上游变动打断。

## 内核与 loader 补丁（`devices/hotdogb/hakios/`）

| 脚本 | 作用 |
|---|---|
| `fix-loader-return.py` | checkpoint 提前触发（`bootcpu` 还没解析、`BootArgs == NULL`）时跳过 `PE_parse_boot_argn`，避免空指针二次异常 |
| `probe-gic-timer.py` | 在每条内核日志点采样 GIC/定时器状态（只读 Group 1 寄存器；Group 0 在非安全 EL1 读会 UNDEF） |
| `vtimer-intid.py` | 虚拟定时器同时接受架构 INTID 27 与本机设备树的 PPI 3（INTID 19） |
| `gic-env.py` | 一次性探测 non-secure EL1 能对 GIC 做什么，结果写进日志供 hung boot 阅读 |
| `hide-rd.py` | 等价上游 `kernel/patches/0006`：`bsd/kern/kern_sysctl.c` 里把 `rd=md0` 抹成空格，避免 launchd 进恢复环境（恢复任务会因缺程序 userspace panic） |
| `loader-hv.py` | 标出 loader 的异常级、关掉 EL2 路由（HCR_EL2 AMO/IMO/FMO）；附带把上游 loader 的 `%llx/%lld` 格式串修为 loader 支持的 `%x/%d` |
| `window-merge.py` | 改 `choose_window()`：收集、排序、合并相邻 `EfiConventionalMemory` 段（6.19 GiB 窗口）；`claim_block()` 对 UEFI 拒绝的整段申请按 32 MB（`BASE_ALIGN`）切分重试，失败时归还已申请部分 |
| `banner.py` | `console.c` 的横幅机型名从上游写死的 `POCO X5 Pro` 改为 `board.dts` 的 `OnePlus 7T` |
| `fix-dylibs.py` | 注入库 CPU subtype 标成 arm64e（0x80000002）并加 ad hoc 签名 |

## UEFI 设备包与覆盖层（`devices/hotdogb/uefi/`）

`apply.sh` 的叠加文件（`files/`）是实际能启动的版本，关键点：

- **`MemoryMapLib.c`**：以 Project Aloha 的 hotdogb 表为底。
  - **`RAM Partition` 合并为一段**：`0xF4000000 .. 0x280000000`（0x18C000000，6312 MB）一条 `Conv` 描述符，替代原来的
    1 GB `RAM Partition`（0x140000000）+ RamPartitionDxe 后加的两段。原因：DxeCore 的 `AllocateAddress` 不能跨 memory-map entry
    （`CoreConvertPagesEx: covers multiple entries`），而这三段相邻却分属三个 entry；声明成一段后 loader 一次申请拿到 6.19 GB。
    `DXE Heap`（`0xC0000000`+752 MB）与 `RAM Partition` 之间的 `0xEF000000..0xF4000000`（80 MB）是 `XNU Payload` 保留区
    （原 64 MB 装不下 21.5 MB 内核 + 47 MB 固件 ramdisk = 68.4 MB payload；UEFI 侧 `MemoryMapLib.c`/`BootShim/Makefile`/`XnuLoader.h`/`apply.sh`
    与 kernel CI 的 `payload-room.py` 一起改成 80 MB）。
  - **`hotdogb.dsc`**：`USE_CUSTOM_DISPLAY_DRIVER=0` —— 不用 Qcom `DisplayDxe`（面板初始化会 fault），由 `SimpleFbDxe` 提供 GOP。
  - **`PILDxe` / `GpiDxe`**：保持启用（恢复原厂顺序）。它们当初 panic 是因为 FV 里缺 `uefiplat.cfg`（UFS 没配好），
    `gen-raw-inc.py` 把 `RawFiles/uefiplat.cfg` 编进 FV 后 UFS 正常；Aloha 的 hotdogb 在同样的 `uefipil.cfg` 下也开着这两个驱动。
  - **`ConfigurationMapLib.c`**：Aloha 的配置项（含 `SecurityFlag 0xC4` 等）。
  - **`BootManager.c`** 调 `XnuLoaderMain`；**`XnuLoader.c`** 失败路径改为挂起（该固件 `ResetSystem` 会掉 900E）。
  - **`Mu_Basecore/`** 下只保留不在 `Resources/MuPatches` 里的 `DebugImageInfo.c`；其余（AsmMacroLib、定时器、UsbBus、BootManagerMenu、AuthService）
    由 `build_uefi.py` 在构建时按 `MuPatches` 打补丁，覆盖上去会让 `git apply` 失败。
- **`BootShim`**（`files/BootShim/{BootShim.S,Makefile}`）：
  - `BootShim.S` 把 FD 拷到 `FD_BASE=0x9FC00000`（`FD_SIZE=0x300000`），若 FD 后面跟着 `XNUP` payload（`PAYLOAD_BASE=0xEF000000`）
    则一并拷过去再跳转；带 `REQUIRES_KERNEL_HEADER=1` 的 `ARMd` 头。
  - 踩过的坑：`build_uefi.py` 会删掉 `BootShim.bin` 再用 `make REQUIRES_KERNEL_HEADER=1 FD_BASE=… FD_SIZE=…` 重编，
    上游 `Makefile` 不传 `PAYLOAD_BASE`，`#ifdef PAYLOAD_BASE` 整段被编掉（112 字节、不拷 payload）。覆盖层里的 `Makefile`
    默认 `PAYLOAD_BASE ?= 0xEF000000`；`apply.sh` 会断言 shim 里有 `movz w3, #0x4E58`（XNUP 检查指令）和
    `movz x5, #0xEF00, lsl #16`（payload 落点），否则拒绝。
- 本机 vendor 固件（`uefi/firmware/hotdogb`）随仓库提交，CI 才能全自动；它就是从本机 `xbl.img` 解出的原样文件。

## 启动流程与镜像

1. `fastboot boot mini8.img`（boot v2 / page 4096 / dtb 独立成段）。镜像内容：
   `gzip(BootShim 176 B + SILICIUM_UEFI.fd 3 MB + xnurda.payload)`。
   `xnurda.payload` 由 `mkpayload.py` 打包：`kernel`、`ramdisk`（小镜像 `m1s9.apfs`，4 MB）、`identity`、
   `loader.efi`、`cmdline`、`usb`/`checkpoint`。
2. ABL → BootShim（FD 拷到 `0x9FC00000`，payload 拷到 `0xEF000000`）→ UEFI SEC/DXE/BDS → `XnuLoaderMain` → loader.efi。
3. loader 重新枚举为 fastboot 设备 `xnuloader`。主机：
   `fastboot oem ramdisk` + `fastboot stage <系统镜像>`（> 4 GiB−1 时按 3.5 GiB 分片，后续片用 `oem ramdisk append`）
   → `fastboot oem run 0`。
4. 内核用驻留的 `md0`（系统镜像）和 payload 里的 `m1s9.apfs`（`md1`）：`stage0` 把 `md1` 挂到 `/hakios` 并 exec 其中的 `init`，
   `init` 从 `etc/var.skel` 铺 `/private/var`，跑 `etc/rc`，最后 `exec /sbin/launchd.darwin`。

**内存窗与镜像上限**（与上游 `Documentation/ram-budget.md` 对照）：

- 窗口：`0xF4000000..0x280000000` = `0x18C000000` = 6.19 GiB（6,635 MB）。
- 内核 `memSize = window − PANIC_LOG_RESERVE`，日志里就是 `memory 6335 MB`。
- 驻留镜像可用区 = `window − RESIDENT_RD_OFFSET(128 MiB) − RESIDENT_RD_RESERVE(768 MiB)` = **5.31 GiB**；
  内核/ramdisk 静态区必须在 `win_base + 128 MiB` 以下（内核 ~21 MB + 小镜像 4 MB，没问题）。
- **fastboot 单次下载 4 GiB−1**（协议 8 个十六进制位；loader 的 `max-download-size` 也只报到 `0xffffffff`）：
  上游 `mkimage26.py --prune` 的完整系统镜像约 **4.60 GB**，所以上传要分片；上游脚本自身也带同样的 `> 0xffffffff` 检查
  （RAM 镜像会在打包后报错退出；`--metal` 是给刷机用的，更大）。打包直接用上游 `tools/apfs/mkapfs.py -z` 即可。
- 完整镜像驻留后留给 Darwin 的 RAM ≈ `6335 MiB − 4391 MiB ≈ 1.9 GiB`（上游预算里 2.0 GB 属于 marginal）。
- **rdtail / spill**：xnu-uefi 0.8.0 的 spill 把驻留镜像尾部搬出内核窗口到窗口外空闲 RAM（`rdtail.py`：loader 的
  `spill.c` + 内核 `bsd/dev/memdev.c`，`rdtail=ADDRESS:BYTES,...`）。hotdogb 窗口外空闲段 554+411+16+13 MB
  （80 MB payload 后约 979 MB），`SPILL_LEAVE=128 MB` 留给固件；`spill_claim()` 在原逻辑下因 411 MB 段需要
  `411+128 > 440` 被整段跳过（只搬 549 MB），改为可拆取 `free_bytes − SPILL_LEAVE` 后实测搬走 **851 MB**
  （2 段：`0xc0000000+0x21a68000`、`0xa1fac000+0x138c8000`），窗口内驻留从 4391 MiB 降到约 3579 MiB，
  Darwin 可用约 2.7 GiB。

**本地构建镜像（WSL）要点**（脚本在 `test/`，不在本仓库）：

- Wi-Fi 固件（`fw/`：modem.mdt/b*、wlanmdsp.mbn、bdwlan.bin、firmware-5.bin、`0-rmtfs-ram` 与 `nv-modemst1/2`、
  `nv-fsg`、`nv-fsc`）也打在 md1 小镜像里；打包时必须 **`mkapfs.py -z --plain fw/0-rmtfs-ram`**，让 3 MB 的全零
  RMTFS 池原地存放（不进压缩 resource fork），内核才能真正拿到 <4 GiB 物理连续的池（`mpss_storage_prepare` 的
  `kvtophys` 检查；否则 step 10 静默失败）。NV 快照来自本机 `modemst1/2/fsg/fsc` 分区（2/2/2/0.125 MB）。
- 小镜像 `m1s9.apfs`（4 MB）：26 个 24B119 dylib、`HakiosAudio.driver`、19 行 `inject.conf`、`var.skel`、
  `stage0`/`init`/`child`、`etc/var` 模板。
- 系统镜像：上游 `mkimage26.py --prune` 产出树（`tree-mk2`，63,021 个文件，11 GB raw；含上游裁剪规则、550 个 LaunchDaemons、
  37 个 LaunchAngels、launchd job cache、`HakiosImageID`、`Filesystems`、5 个恢复盘程序覆盖件、FIPS dyld 补丁）→
  `mkapfs.py -z` → `min34.apfs` ≈ 4.60 GB。
  `tree-4g` 是在 4 GiB 窗口时期额外裁剪的树（15,187 文件，3.06 GB 镜像），缺 CoreData `.momd`（511 vs 1327）等资源，
  导致 daemon 崩溃；现在窗口够大，回到完整树。
- FIPS：首次启动日志里的 `In variable` / `MAC generated` 回填后由上游 `darwin/tools/fips26.py` 改写 dyld 缓存 `.21` 里的 HMAC 并重签。
- `rd=md0` 由内核补丁（`hide-rd.py`）对 `sysctl kern.bootargs` 的输出抹掉；恢复盘 5 个程序 24B119 没有，
  用 `/bin/df` 原样副本 + `CSIdentityOverride=com.apple.df`（重签会破坏 `__LINKEDIT` 导出表）。

## 启动镜像的硬要求（boot v2 / page 4096 / dtb 声明）

上游 `arch/arm64/boot/mkboot.py` 默认 `header v1`、`PAGE = 2048`，dtb 追加在 gzip 流后且 header 里 `dtb_size` 为 0；
在 hotdogb 上会掉回 fastboot。本机 ABL 需要：

| 项 | 上游默认 | 本机需要 |
|---|---|---|
| header | v1 | **v2**（ABL 只认 v2 里声明的 dtb） |
| page | 2048 | **4096** |
| dtb | 追加、不声明 | **独立页对齐段 + `dtb_size` / `dtb_addr`** |

另外 `fastboot boot` 下 **`dtbo` 分区必须清空**：header v2 时 ABL 会拿镜像里的 dtb 当 base 去合成本机 `dtbo` 的 16 个
overlay，合成失败就不交控制权（`fastboot boot` 仍回 `OKAY` 但停在 fastboot）。把 `dtbo` 清空后 ABL 跳过合成、直接用镜像里的树。
原厂 `dtbo.img` 备份着，`fastboot flash dtbo dtbo.img` 即可恢复。`patches/hakios/0001-boot-image-v2-page-4096.patch`
是给上游 `mkboot.py` 的对应改动（参考），CI/本机实际用 `tools/pack-bootimg.py` 与 `test/.hk-mkimg.py` 打包。

## 目录

```
devices/hotdogb/
  README.md                   设备细节（地址、板级包、内存图）
  device.conf                 地址与启动参数（每个值都标了出处）
  hakios/                     补丁脚本 + board.dts / soc.dtsi
  uefi/
    apply.sh                  Mu-Silicium 固定提交、子模块、覆盖层、dtb、RAW.inc
    board/device-tree.dtb.b64 本机设备树（gzip+base64）
    firmware/hotdogb/         本机 DXE 驱动 + RawFiles（285 文件，12 MB）
    files/                    覆盖层（见上）
tools/
  cfg-to-memmap.py            uefiplat.cfg → MemoryMapLib.c
  extract-hotdogb-uefi.py     xbl.img → Binaries/hotdogb
  extract-dtb.py              stock boot.img → device-tree.dtb
  gen-raw-inc.py              按 Binaries 实际文件重写 RAW.inc
  pack-bootimg.py             FD → boot.img（v2 / 4096 / dtb 声明）
patches/hakios/               给上游 mkboot.py 的 boot v2 补丁（参考/备用）
.github/workflows/            build-uefi.yml  build-kernel.yml
docs/ANALYSIS.md              硬件对照与取证
```

## 数据来源与边界

- `FD_BASE` / `FD_SIZE`：本机 `xbl.img` ELF 段表（`vaddr=0x9FC00000, filesz=0x240000`，UEFI FD 窗口 3 MB）。
- `FB_BASE`：本机原厂 DTB 的 `reserved-memory/cont_splash_region`（`0x9C000000 + 0x2400000`）。
- 内存图：初版由 `xbl.img` 里的 `uefiplat.cfg` 转出；现用 Aloha 的 hotdogb 表并合并 RAM Partition（见上）。
- 仓库不含任何 Apple 文件（内核、用户空间、系统镜像都由使用者自行用 IPSW 构建）；`uefi/firmware/hotdogb` 是本机原厂
  DXE 固件，仅为让 CI 能独立编出固件。
