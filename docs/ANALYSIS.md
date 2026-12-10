# hotdogb 硬件取证与对照

所有数值都来自**本机固件**，不是从 raphael 抄的。三份源头：

| 来源 | 是什么 | 怎么取 |
|---|---|---|
| `backup/boot_a.img` | 原厂 boot 镜像，内含完整 DTB | 拆 boot v2 头 → `dtb` 段 → `dtc -I dtb -O dts` |
| `xbl.img` | XBL（SBL + UEFI）ELF64 | 读 program header，段 11 = `vaddr 0x9FC00000`、`filesz 0x240000` |
| `uefiplat.cfg` | XBL 内的 UEFI 平台配置 | 见下 |

## 1. `xbl.img` 的结构

```
ELF64，入口 0x1481c908，16 个 program header
段 11: off=0x88000  vaddr=0x9FC00000  filesz=0x240000   ← UEFI FD 区
段 12: off=0x2c8000  vaddr=0x14698000  filesz=0x16000    ← AOP/其他
```

这个 FD 区的 FV 头在文件偏移 `0x88028`：

```
FvLength   = 0x240000        (= 段大小)
Attributes = 0x000CFEFF      (erase polarity 1)
HeaderLen  = 0x48            (含 BlockMap：0x1200 × 0x200 = 0x240000)
```

FFS 实际从 `0x88FE8` 开始（header 之后有一大段 0xFF 填充），共三个文件：

| 偏移 | 类型 | 大小 | 内容 |
|---|---|---|---|
| `0x088FE8` | SEC | 258072 | `PE32` + `TE` section，XBL 主体 |
| `0x0C8000` | FREEFORM | 11541 | **`uefiplat.cfg`**：内存图与寄存器图 |
| `0x0CAD18` | FV_IMAGE | 2028637 | `GUIDED` section，压缩的 DXE 固件卷 |

第三个是 DXE 驱动所在，`EFI_SECTION_GUID_DEFINED` / `FV_IMAGE`，GUID 为 `1D301FE9-BE79-4353-91C2-D23BC959AE0C`、`Attributes=0x0001`（`PROCESSING_REQUIRED`）。

**这个 GUID 不是 EDK2 的 LZMA**，而是 `EFI_GUIDED_SECTION_GZIP` —— payload 以 `1f 8b 08` 开头。按 LZMA 去解会一直报错，按 gzip 解则得到：

```
9,672,008 字节（0x939548）的 DXE 固件卷
  DxeCore 1 个、DXE_DRIVER 77 个、APP 1 个、FREEFORM 46 个
```

`tools/extract-hotdogb-uefi.py` 就是按这个路径提取的，产出 79 个 `.efi` + `.inf` + `.depex` 和 44 个 RawFiles，`DXE.inc` 引用的 41 个 `Binaries/hotdogb/…` INF **零缺失**。所以这套 UEFI 用的是本机 XBL 的原件，不需要借 cepheus。

顺带一个有用的发现：RawFiles 里有一整套厂商面板参数，其中

```
Panel-samsung_sofef03f_m_fhd_dsc_cmd.xml
Panel_samsung_sofef03f_m_amoled_fhd_90fps_dsc_cmd.xml
Panel_oppo19696_boe_nt36672c_1080_2400_vid.xml
Panel_oppo19696_jdi_nt36672c_1080_2400_vid.xml
```

`sofef03f` 正是 7T 这块屏（与主线内核补丁里的面板驱动同名），`oppo19696` 是一加内部项目号，两条 1080×2400 的 NT36672C 备选也在，面板 XML 不用自己写。

## 2. `uefiplat.cfg` 关键内存段

```
0x80000000, 0x05700000, "Kernel"
0x85CF0000, 0x00010000, "Boot Info"
0x85F20000, 0x00020000, "AOP CMD DB"
0x86000000, 0x00200000, "SMEM"
0x8B700000, 0x00100000, "PIL Reserved"
0x8B800000, 0x0E600000, "PIL Reserved II"
0x99E00000, 0x01C00000, "DXE Heap"
0x9BA00000, 0x00600000, "Sched Heap"
0x9C000000, 0x02400000, "Display Reserved"     ← FB_BASE
0x9E400000, 0x00F00000, "DBI Dump"
0x9F800000, 0x00200000, "FV Region"
0x9FA00000, 0x00200000, "ABOOT FV"
0x9FC00000, 0x00300000, "UEFI FD"             ← FD_BASE / FD_SIZE
0x9FF00000, 0x0008C000, "SEC Heap"
0x9FF8C000, 0x00001000, "CPU Vectors"
0x9FF8D000, 0x00003000, "MMU PageTables"
0x9FF90000, 0x00040000, "UEFI Stack"
0x9FFF7000, 0x00008000, "Log Buffer"
0x9FFFF000, 0x00001000, "Info Blk"
0xA0000000, 0x04C00000, "MLVM_APSS"
0xA8800000, 0x07800000, "MLVM_1"
0xB0400000, 0x09000000, "MLVM"
```

低 1 GB 到 `0xB9400000` 为止，之后（`0xF0000000` 起）是空闲 DDR —— 这也是 `PAYLOAD_BASE` 取 `0xF0000000` 的依据，仍需真机确认。

## 3. 与 raphael 的逐项对照

| 项 | raphael（`device.conf` / `MemoryMapLib.c`） | hotdogb（本机取证） | 结论 |
|---|---|---|---|
| SoC | SM8150 | SM8150-AC | 同族 |
| GIC dist/redist | `0x17A00000` / `0x17A60000` | `<0x17a00000 0x10000 0x17a60000 0x100000>` | 一致 |
| timer 虚拟 PPI | `<1 3 f08>` | `<1 3 f08>` | 一致，`gic_timer_irq=19` |
| CPU | 8 核，4×`0x400` + 4×`0x6cc` | 8 核，同上 | 一致 |
| FB | `0x9C000000` | `0x9C000000 + 0x2400000` | 一致 |
| UEFI FD | `0x9FC00000`，3 MB | 段 `0x9FC00000`，`0x240000` | 一致 |
| GPU | Adreno 640 | Adreno 640 | 一致 |
| WiFi | WCN3990 / ath10k | WCN3990 / ath10k | 一致 |
| 触摸 | Goodix GT9886（SPI bit-bang） | **Synaptics S3706A（I2C，SE17/0xc80000，addr 0x20）** | **需新驱动** |
| 面板 | 三星 1080×2340 | **sofef03f 1080×2400 DSC** | **需新 panel XML** |
| 内存图 | 手写表（含 HYP、DXE Heap 到 0xD0000000） | 见上面 cfg | **必须用本机表** |

## 4. 触摸（后续写 `hk_synaptics.c` 的依据）

厂商 DTB（`dtbo_a.img` 里 project `0x49b1` = 18865）与运行中的 Android 双向核对过：

```
i2c 总线    c80000.i2c（SE17），1 MHz
地址        0x20
中断        gpio122，level low（0x2008）
复位        gpio80（厂商 dtbo 的 reset-gpio = <0x50 …>）
供电        PM8150 LDO17（3008000 µV，实测 enabled、1 个使用者）
IO 供电     tp_1v8（gpio119 控制）
坐标        1079 × 2399，TX/RX 15 × 34
产品        Synaptics S3706A，RMI4（f01 接 input）
```

Linux 侧 rmi4 走 I2C 传输；XNU 这边没有 RMI4 栈，需要按 `hk_touch` 的接口重实现：读 f12 的 2D 数据包（0x0C 类），上报 `/dev/hk-touch`。

## 5. 待确认

1. `PAYLOAD_BASE=0xF0000000` 在 hotdogb 上是否真的空闲（低 1 GB 只到 `0xB9400000`，8 GB 机器的高位 DDR 起点要看 XBL 的 DDR 训练结果）。
2. 面板初始化：`0x0AE71000` 处的 command-mode autorefresh 是 raphael 的特例，hotdogb 是否同构未验证。
3. `DiplayDxe` 用厂商自带的（`USE_CUSTOM_DISPLAY_DRIVER=1`）还是 Mu-Silicium 的 `SimpleFbDxe`，要真机看了才定。
