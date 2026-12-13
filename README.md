# UniXNU-liuqin

**简体中文** · 小米平板 6 Pro（代号 `liuqin`，高通 SM8475 / 骁龙 8+ Gen1）的 UniXNU / 原生 iPadOS 18.7.10（`22H374` / Darwin 24）实验性设备仓库。

本仓库从 [UniXNU-pong](https://github.com/Chengdong-Yu/UniXNU-pong)（Nothing Phone (2)，同为 SM8475）派生：SoC 层基础架构（CPU、GICv3、UFS、SMMU、PMIC 按键、Adreno 730、QCA6490、Darwin 24 内核补丁与打包链路）沿用共享的 `PongPlatform24` 实现，板级硬件配置、触控/背光/键盘适配与内存表为 `liuqin` 实机适配。名称中的 `pong_*` 标识代表共享 SM8475 实现而非机型专有代码；原 pong 说明保留在 [README.pong.md](README.pong.md)。

配套固件仓库：[uefi-liuqin](https://github.com/document97/uefi-liuqin)（`liuqin` 分支，含 `Platforms/Xiaomi/liuqinPkg`）。

> **⚠️ 重要说明（实验状态，远不可日用）**
> - 本项目仅为**早期实验性验证 / 交接基线**，目前能够通过纯内存 `fastboot boot` 亮屏进入 iPadOS 18.7.10 桌面，但**距离日常可用差距很大**：存在明显掉帧/卡顿、Safari 复杂网页分块渲染错误与频繁崩溃白屏、无声音、无蓝牙、Wi-Fi 偶发断连、苹果云端服务（App Store 等）不可用等大量未解决问题。**不建议普通用户刷机尝鲜**。
> - **硬件配置强限制**：本仓库所有内存表、分区 LBA 布局与固件验证**仅基于作者实机 `8 GB RAM + 128 GB UFS`（CSOT 屏幕面板）配置**。**其他内存/存储组合（如 `8+256`、`12+256`、`12+512`）不可直接套用，必须自行适配**（见下文「硬件配置限制」）。
> - **接手开发者请先阅读**：[docs/HANDOFF-2026-12.zh.md](docs/HANDOFF-2026-12.zh.md)（完整记录当前已验证基线、排查过程、未解问题根因线索及 CI 迭代方式）。

## 硬件配置限制（必读）

本仓库仅在 **小米平板 6 Pro `8 GB + 128 GB`（CSOT 屏幕，MIUI 基线 `V14.0.9.0.TMYCNXM`）** 上实测，其他配置请务必自行修改后再构建，**切勿直接刷入**：

1. **非 8 GB 内存（如 12 GB 版）**：`configs/liuqin-memory-sm8475.json` 与 `dts/liuqin.dts` 仅对应 8 GB 机型 DRAM 分段，需按本机内存布局使用 `scripts/gen-liuqin-memory.py --dram ...` 重新生成并核对保留区。
2. **非 128 GB 存储（如 256 GB / 512 GB 版）**：`board.toml` 中 `[userdata]` 的 `first_lba` / `last_lba`（`0x2A1600`–`0x1D143FA`，约 105.795 GiB）是按 128 GB 机型实测硬编码的；其他容量机型必须先核对本机 `userdata` 分区 GPT 区间并修改 `board.toml` 后重新构建 `userdata.sparse.img`。
3. **其他屏幕/触控批次**：当前显示参数与 NT36532 触控固件仅针对实机 CSOT 面板验证，如存在其他供应商面板需自行适配。

## 真机功能状态

| 模块 | 状态 | 实际现状与局限 |
| --- | --- | --- |
| UEFI & DarwinBoot | 🟡 可启动 | `uefi-liuqin`（`liuqinPkg`，SimpleFb GOP `1800×2880`，FD `0xA7100000`），Android boot v4 + `PONGFAT1`；仅 `8+128` 验证 |
| XNU Darwin 24 & 8 核 SMP | 🟡 可进系统 | 8 核可启动（GICv3、CNTV、SMP `cntvoff` 同步）；需关闭两项 dev 关中断/抢占看门狗以避免误 panic |
| UFS & APFS 根卷 | 🟡 可挂载 | `userdata` 挂载 `OS` / `SystemOS` / `Data` 卷；分区几何硬编码为 128 GB 版，首次刷写会清空原系统数据 |
| 显示与 GPU（Adreno 730） | 🟠 勉强可用 / 问题较多 | `NativeAdreno` + `MiniIOMobileFramebuffer` 原生 `1800×2880 @ 2x` 可点亮桌面，但**帧率限制未根本解决、整体仍有明显掉帧卡顿**；Safari 复杂网页存在严重分块黑/灰块渲染错误，且 `WebKit.GPU` 频繁触及 684 MB Jetsam 白屏；实验性提帧选项在开机 3.5–4.5 分钟后会触发 `backboardd` `281.7 ms` GPU 卡死白屏；Turnip GMEM 会引发红蓝剧烈频闪，只能禁用 |
| 触控（NT36532 SPI） | 🟡 基本可用 | `drivers/LiuqinTouch/liuqin_nvt.c`（QUP0 SE4 `spi@990000`，IRQ `gpio21`，CSOT 固件内嵌），仅验证 CSOT 面板 |
| 背光（KTZ8866 I2C） | 🟡 基本可用 | `drivers/PongPower/LiuqinBacklight.cpp`（QUP0 SE1 `i2c@984000` `0x11`），支持亮度滑块调节 |
| 2.8K 原生软键盘 | 🟡 基本可用 | `userland/ui_compat18.c` 通过用户态 hook 绕过 `TextInputUI` 815pt 阈值、调整 iPad `0x17→0x19` 键盘样式与高度 |
| 电池与实体按键 | 🟡 基本可用 | ADSP PAS1（`0x9fd00000`）+ PMIC GLINK 电量/充电状态；电源键与音量键可响应 |
| USB-CDC 串口与 Panic 诊断 | 🟡 调试可用 | DWC3 USB-CDC 实时内核串口 + `0xA7000000` 2 MiB ramoops + panic 同步刷出（`pong_usb_panic_flush`） |
| Wi-Fi（QCA6490 / `ath11k`） | 🟠 基本可用但不稳定 | 仅支持 Open 与 WPA2-PSK（不支持 WPA3 / 802.1X）；偶发冷启动 WPA 握手超时连不上网，需开关 Wi-Fi 恢复；SPI 141 MSI 与吞吐表现仍待优化 |
| App Store / 苹果云端服务 | ❌ 不可用 | 无有效激活与云端凭证，App Store、天气等应用页面空白或无法正常加载 |
| 音频（4× CS35L41） | ❌ 未适配 | 当前完全无声（`pong_audio=0`），需替换 pong 的 TFA9873 编解码层 |
| 蓝牙（QCA6490 BT） | ❌ 未适配 | 不可用，驱动尚未接入 |
| 相机 / 传感器 / 其他外设 | ❌ 未适配 | 未适配；后台存在 `cameracaptured` 27 MB 循环 Jetsam 与 `AegirPoster` `SIGABRT` |

### 主要已知问题（详见 [docs/HANDOFF-2026-12.zh.md](docs/HANDOFF-2026-12.zh.md)）
- **帧率与流畅度未解决**：默认保守配置下掉帧和卡顿感依然明显；拉高 GPU 频率仅能略微改善体验，并未解决实际帧率限制。
- **Safari 网页分块渲染异常 & `WebKit.GPU` 684 MB Jetsam 白屏**：打开 `cn.bing.com` 等复杂网页会出现大片 `1024×1024` 暗灰/黑块瓦片错乱，且浏览 10–60 秒后 `com.apple.WebKit.GPU` 极易因 `MiniIOSurface` 缺少真实 `VM_PURGABLE_VOLATILE` 回收与 selector 44（`IOSurfaceSetOwnershipIdentity`）触及 684 MB 高水位被杀导致白屏。
- **实验性高帧率开关触发定时白屏（默认关闭）**：启用 `fb_beat=0` + `pong_scanout_opt=1` 虽可抬高帧率，但开机约 3.5–4.5 分钟后会触发 `backboardd` `281.7 ms` 硬件卡顿并直接白屏（降频至 710 MHz 仍复现，并非纯过热降频），默认配置已关闭。
- **Turnip GMEM 严重花屏（`pong_gmem=1`，默认关闭）**：当前 `userdata` 中的 Turnip 开启 GMEM 会导致屏幕与图标剧烈红蓝高频频闪，默认强制 `pong_gmem=0`（`sysmem,nocb`）。
- **Wi-Fi 稳定性有限**：仅支持 Open / WPA2-Personal；偶发连不上网或停在 WPA 握手阶段（`169.254.x.x`），需手动在设置中开关 Wi-Fi 重试。
- **仅适配 `8 GB + 128 GB` 机型**：其他内存与存储组合需自行修改内存表与 `board.toml` `[userdata]` 分区几何并重新打包。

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
[UniXNU](https://github.com/UniXNU/UniXNU)、[UniXNU-pong](https://github.com/Chengdong-Yu/UniXNU-pong) / [uefi-pong](https://github.com/Chengdong-Yu/uefi-pong)、[UniXNU-sheng](https://github.com/Chengdong-Yu/UniXNU-sheng)、[Project Silicium](https://github.com/Project-Silicium/Mu-Silicium)，以及 liuqin 相关开源项目与资料：[QPRS-6/iPadOS18-liuqin](https://github.com/QPRS-6/iPadOS18-liuqin)、[yzddmr6/xiaomipad-6pro-mainline](https://github.com/yzddmr6/xiaomipad-6pro-mainline)。
