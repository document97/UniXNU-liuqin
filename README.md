# UniXNU-liuqin

**简体中文** · 小米平板 6 Pro（代号 `liuqin`，高通 SM8475 / 骁龙 8+ Gen1，8 GB / 128 GB）的 UniXNU / 原生 iPadOS 18.7.10（`22H374` / Darwin 24）设备仓库。

本仓库从 [UniXNU-pong](https://github.com/Chengdong-Yu/UniXNU-pong)（Nothing Phone (2)，同为 SM8475）派生：SoC 层基础架构（CPU、GICv3、UFS、SMMU、PMIC 按键、Adreno 730、QCA6490、Darwin 24 内核补丁与打包链路）沿用共享的 `PongPlatform24` 实现，板级硬件配置、触控/背光/键盘适配与内存表均为 `liuqin` 专有实现。名称中的 `pong_*` 标识代表共享 SM8475 实现而非机型专有代码；原 pong 说明保留在 [README.pong.md](README.pong.md)。

配套固件仓库：[uefi-liuqin](https://github.com/document97/uefi-liuqin)（`liuqin` 分支，含 `Platforms/Xiaomi/liuqinPkg`）。

> **当前真机状态（2026-12 交接基线）**：已在小米平板 6 Pro 实机上通过纯内存 `fastboot boot` 启动至 **原生 2.8K（`1800×2880` / `900×1440 @ 2x`）iPadOS 18.7.10 桌面**，Adreno 730 GPU 硬件加速、NT36532 触控、KTZ8866 背光、2.8K 原生软键盘、ADSP 电池、USB-CDC 调试串口与 QCA6490 Wi-Fi 联网均已跑通。
>
> **接手开发者请优先阅读**：[docs/HANDOFF-2026-12.zh.md](docs/HANDOFF-2026-12.zh.md)（完整记录了已验证基线、GPU/Metal 缓存与 VA 优化、待修问题根因线索及快速 CI 迭代方式）。

## 真机功能状态

| 模块 | 状态 | 说明 |
| --- | --- | --- |
| UEFI & DarwinBoot | ✅ 已实机验证 | `uefi-liuqin`（`liuqinPkg`，SimpleFb GOP `1800×2880`，FD `0xA7100000`），Android boot v4 + `PONGFAT1` |
| XNU Darwin 24 & 8 核 SMP | ✅ 已实机验证 | 8 核正常启动（GICv3、CNTV、SMP `cntvoff` 同步）；已关闭 dev 关中断/抢占看门狗误报 |
| UFS & APFS 根卷 | ✅ 已实机验证 | `userdata`（105.795 GiB）挂载 `OS` / `SystemOS` / `Data` 卷 |
| 显示与 GPU（Adreno 730） | 🟡 实机可用（渲染/帧率待继续优化） | `NativeAdreno` + `MiniIOMobileFramebuffer` 原生 `1800×2880 @ 2x` 硬件渲染（liuqin 原厂 ZAP）；已完成 `max_pages=8`、GPU VA 扩容、IOSurface 显式同步（刷缓存降 5×）与 `surfaceBuffer` OOM 重试；Safari 瓦片异常与实验性无节拍提帧白屏待进一步定位（见交接文档） |
| 触控（NT36532 SPI） | ✅ 已实机验证 | `drivers/LiuqinTouch/liuqin_nvt.c`（QUP0 SE4 `spi@990000`，IRQ `gpio21`，CSOT 固件内嵌） |
| 背光（KTZ8866 I2C） | ✅ 已实机验证 | `drivers/PongPower/LiuqinBacklight.cpp`（QUP0 SE1 `i2c@984000` `0x11`，支持亮度滑块调节） |
| 2.8K 原生软键盘 | ✅ 已实机验证 | `userland/ui_compat18.c`（全局生效，修复 `TextInputUI` 815pt 阈值、iPad `0x17→0x19` 键盘样式与 `900×310` 等比高度） |
| 电池与实体按键 | ✅ 已实机验证 | ADSP PAS1（`0x9fd00000`）+ PMIC GLINK 电量/充电状态；电源键与音量键正常 |
| USB-CDC 串口与 Panic 诊断 | ✅ 已实机验证 | DWC3 USB-CDC 实时内核串口 + `0xA7000000` 2 MiB ramoops + panic 同步刷出（`pong_usb_panic_flush`） |
| Wi-Fi（QCA6490 / `ath11k`） | ✅ 实机可用（持续优化） | 已可扫描、WPA2-PSK 关联、DHCPv4 与百 MB 级联网（移除 `ldoe7`/`smpe3`、O(1) DMA slab、BPF ARP tap）；偶发 WPA 握手超时可开关 Wi-Fi 恢复，SPI 141 MSI 与吞吐仍可继续打磨 |
| 音频（4× CS35L41） | ⬜ 未适配 | 当前 `pong_audio=0`，需替换 pong 的 TFA9873 编解码层 |
| 蓝牙（QCA6490 BT） | ⬜ 未适配 | 原厂固件已提取，驱动尚未接入 |

### 已知问题（详见 [docs/HANDOFF-2026-12.zh.md](docs/HANDOFF-2026-12.zh.md)）
- **Safari 网页分块渲染异常 & `WebKit.GPU` 684 MB Jetsam 白屏**：`cn.bing.com` 等复杂网页会出现 `1024×1024` 暗灰/黑块瓦片，且浏览 10–60 秒后 `com.apple.WebKit.GPU` 易因 `MiniIOSurface` 缺少真 `VM_PURGABLE_VOLATILE` 回收与 selector 44（`IOSurfaceSetOwnershipIdentity`）触及 684 MB 高水位被杀。
- **实验性高帧率开关（默认关闭）**：`fb_beat=0` + `pong_scanout_opt=1` 可将峰值推至 67 FPS，但开机 3.5–4.5 分钟后会触发 `backboardd` `281.7 ms` 硬件卡顿并白屏，默认配置已关闭以保证稳定性。
- **Turnip GMEM（`pong_gmem=1`，默认关闭）**：当前 `userdata` 中的 Turnip 开启 GMEM 会引发红蓝通道高频频闪，默认保持 `pong_gmem=0`（`sysmem,nocb`）。
- **Wi-Fi**：仅支持 Open 与 WPA2-Personal（不含 802.1X 企业网与纯 WPA3-SAE）；极少数冷启动可能停在 WPA 握手，在设置中开关一次 Wi-Fi 即可。
- **12 GB 内存版**：当前内存表针对 8 GB 版；12 GB 版需自行用 `scripts/gen-liuqin-memory.py --dram ...` 重新生成。

## 与 UniXNU-pong 的主要差异

| 项目 | liuqin 实现 | 对应文件 |
| --- | --- | --- |
| 内存与保留区 | 8 GB 版 5 段 DRAM；保留区取主线 DTS、原厂 `uefiplat.cfg` 与 SM8475 实测并集 | `configs/liuqin-memory-sm8475.json`、`scripts/gen-liuqin-memory.py` |
| 设备树与板级配置 | `dts/liuqin.dts`（含 liuqin 专有 PCIe0 PHY 序列、触控、按键、内存）；`--board liuqin` | `dts/liuqin.dts`、`configs/liuqin-board.json` |
| 屏幕与 2.8K UI 适配 | CSOT `1800×2880` 双 DSI LCD（2x 缩放）；iPadOS 18 `libpong-ui18.dylib` 2.8K 键盘适配 | `userland/ui_compat18.c`、`.github/workflows/build-ui.yml` |
| 背光 | KTZ8866（`i2c@984000` `0x11`），替换 pong 的 OLED DSI 背光 | `drivers/PongPower/LiuqinBacklight.cpp` |
| 触控 | Novatek NT36532 SPI（同总线 `spi@990000` / `gpio21`，无独立复位脚，运行时下载固件） | `drivers/LiuqinTouch/liuqin_nvt.c` |
| ADSP & 电池 | PAS1 位于 liuqin 专有 `adsp_region`（`0x9fd00000`）；从分片 `adsp.mdt/.bNN` 合并 `adsp.mbn` | `drivers/PongPower/PongAdsp.cpp`、`scripts/merge-qcom-mdt.py` |
| Wi-Fi | QCA6490 使用小米校准文件 `bd_m81gf.elf`，移除 `ldoe7`（`pmr735a_l7`）与 `smpe3` 升压 | `configs/pong-wifi-sm8475.json`、`drivers/PongWifi/` |
| Ramoops 与 USB 调试 | 2 MiB ramoops 重定位至原厂 `0xA7000000`；DWC3 CDC 控制台支持 panic 时同步刷出堆栈 | `drivers/PongUsb/PongUsbDevice.h`、`patches/xnu-ipados18/` |
| 启动镜像封装 | 原厂 `vendor_boot` Cape SoC DTB + `uefi-liuqin` FD + `PONGFAT1` CRC32 校验 | `scripts/build-bootimg.py`、`scripts/check-pongfat-crc.py` |

## 构建与启动说明

所有构建均通过 **GitHub Actions** 完成，仓库不包含任何 Apple、小米或高通私有二进制文件。

### 1. 准备仓库 Secrets 与原厂固件输入
在仓库 `Settings → Secrets and variables → Actions` 配置：
- `LIUQIN_ARTIFACT_PASSWORD`（≥12 位）：所有含原厂/Apple 字节的 CI 产物均以 AES-256 7z（`-mhe=on`）加密上传。
- `UNIXNU_UNIQUE_CHIP_ID`（8 位十六进制）：生成本地软件身份用。

原厂输入（Cape DTB、`uefi.elf`、触控/WLAN/ADSP/ZAP 固件）取自平板对应版本线刷包/完整 OTA（当前基线 `V14.0.9.0.TMYCNXM`），加密后放在 `uefi-liuqin` 的对应 Release 中；本地提取可用 `tools/fetch-liuqin-stock.py`。

### 2. 阶段 1：仅验证 UEFI 启动菜单
在 `uefi-liuqin` 运行 Actions → **liuqin UEFI**，下载并解密 `Mu-liuqin.img`：
```sh
fastboot boot Mu-liuqin.img
```
（纯内存引导，不写入任何分区；长按电源键即可回到原系统。）

### 3. 阶段 2：构建内核、Userdata 与启动镜像
- **完整构建（首次装系统卷）**：运行本仓库 Actions → **package**（`.github/workflows/package.yml`），传入 iPadOS 18.7.10 (`22H374`) 的 `ipsw_url`。
  - 会生成加密的 `userdata.sparse.img`（按 `board.toml` 中 `[userdata]` 的 GPT LBA 区间构建，首次安装需刷写 `userdata`，**会清空平板原数据**）与启动镜像 `liuqin-xnu-initial.img`。
- **快速仅编内核/Boot（复用已刷 userdata）**：运行 **package** 时设置 `reuse_userdata_run=<已刷 userdata 的 run ID>`（并确保 `ci-volume-layout.json` 与平板已刷卷 UUID 一致），跳过 50+ 分钟的 userdata 构建，仅重编内核与 `liuqin-xnu-initial.img`。
- **极速仅编用户态 UI dylib（~35 秒）**：修改 `userland/*.c` 后可直接运行 Actions → **build-ui-dylib**（`.github/workflows/build-ui.yml`）。

### 4. 上机与串口日志抓取
- 日常测试内核改动**只用纯内存引导**，不刷写 `boot` 分区：
  ```sh
  python3 scripts/check-pongfat-crc.py liuqin-xnu-initial.img
  fastboot boot liuqin-xnu-initial.img
  ```
- 若手动修改过 `liuqin-xnu-initial.img` 内的 FAT payload 或 boot-args，**必须**执行 `python3 scripts/check-pongfat-crc.py --fix <img路径>` 重算 `PONGFAT1` CRC32，否则 UEFI 会静默丢弃 payload（详见 [docs/pongfat-crc.zh.md](docs/pongfat-crc.zh.md)）。
- Windows 抓取 USB-CDC 串口日志：`scripts/capture-pong-usb-console-windows.py`（详见 [docs/USB-LOGGING-PLAN.zh.md](docs/USB-LOGGING-PLAN.zh.md)）。

## 风险与声明
- **数据风险**：刷写 `userdata` 会清空平板上的 Android 数据，请提前完整备份；日常开发调试仅需 `fastboot boot`，无需反复刷写分区。
- **合规声明**：本仓库仅包含开源适配代码、板级配置与移植记录，不包含任何 Apple、小米或高通的闭源二进制。在非 Apple 硬件上运行 iPadOS 违反 Apple 软件许可协议，本项目仅供技术研究与学习。

## 致谢
[UniXNU](https://github.com/UniXNU/UniXNU)、[UniXNU-pong](https://github.com/Chengdong-Yu/UniXNU-pong) / [uefi-pong](https://github.com/Chengdong-Yu/uefi-pong)、[UniXNU-sheng](https://github.com/Chengdong-Yu/UniXNU-sheng)、[Project Silicium](https://github.com/Project-Silicium/Mu-Silicium)，以及 liuqin 前期开源资料：[1696108518/UniXNU-liuqin](https://github.com/1696108518/UniXNU-liuqin)、[1696108518/iPadOS-liuqin](https://github.com/1696108518/iPadOS-liuqin)、[yzddmr6/xiaomipad-6pro-mainline](https://github.com/yzddmr6/xiaomipad-6pro-mainline)。
