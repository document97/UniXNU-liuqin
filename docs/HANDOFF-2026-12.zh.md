# 小米平板 6 Pro（`liuqin`）移植交接说明（2026-12）

> 面向接手本仓库的开发者：记录截至 **2026-12-09** 的实机验证基线、已解决的根因、尚未解决的问题及其精确排查线索，避免重复踩坑。

## 1. 当前实机基线

- **目标机型**：Xiaomi Pad 6 Pro（`liuqin`，SM8475 / Cape，8 GB RAM / 128 GB UFS，CSOT NT36532 `1800×2880` LCD，KTZ8866 背光，NT36532 SPI 触控，QCA6490 Wi-Fi）
- **目标系统**：原生 iPadOS 18.7.10（`22H374` / Darwin 24 / XNU `11417.140.69`）
- **配套固件仓库**：[uefi-liuqin](https://github.com/document97/uefi-liuqin)（`liuqin` 分支，HEAD `4948383`）
- **已验证可稳定进桌面的完整 CI 基线**：
  - `userdata` 构建：`package.yml` run `46603935169`（卷 UUID 已记录在 `ci-volume-layout.json`）
  - 含全部内核 GPU/VA/缓存修复的最近一次绿灯内核构建：`package.yml` run `47310475626`（`reuse_userdata_run=46603935169`，基于提交 `7697ee3`）
  - 仅更新 `userland/ui_compat18.c` 可走 35 秒快速流水线 `.github/workflows/build-ui.yml`（产物发布在 rolling release `ui-dylib-latest`）

### 已实机验证可用的模块

- UEFI + DarwinBoot（`uefi-liuqin`，`PONGFAT1` CRC32 校验通过，`fastboot boot` 纯内存引导）
- 8 核 SMP（GICv3、CNTV、`cntvoff` 同步）与 UFS / APFS `OS` / `SystemOS` / `Data` 卷读写挂载
- Adreno 730 硬件渲染（`NativeAdreno` + `MiniIOMobileFramebuffer` + `PongMetal` 原生 `1800×2880 @ 2x`）
- NT36532 SPI 触控（固件内嵌、运行时自动下载）、KTZ8866 I2C 背光滑块、电源/音量实体键、ADSP + PMIC GLINK 电池状态
- 2.8K 原生软键盘（`userland/ui_compat18.c` 全局生效，修复 `TextInputUI` 815pt 阈值、`0x17→0x19` 键盘样式与 `900×310` 等比高度）
- QCA6490 Wi-Fi（小米 `bd_m81gf.elf` 校准、移除 liuqin 无的 `ldoe7`/`smpe3`、O(1) DMA slab、BPF ARP tap，已实测可扫描、WPA2-PSK 关联、DHCPv4 与百 MB 级稳定传输）
- DWC3 USB-CDC 实时串口控制台 + `0xA7000000` ramoops + panic 同步刷出

## 2. 2026-12 已完成并验证的 GPU / 稳定性改动

1. **内核缓存维护抢占分批**（`drivers/PongAdreno/cpu/NativeAdrenoCpu.cpp`，`a1a2621`）：
   - 将单次 `dc civac` 批处理上限从 64 页降至 `max_pages=8`，消除长时关抢占尖刺。
2. **GPU VA 池扩容**（`drivers/PongAdreno/`，`a1a2621`）：
   - 32-bit 共享 VA 扩至 `0x04000000..0x100000000`：`backboardd` 1024 MiB、`SpringBoard` 384 MiB、`MobileSafari` / `com.apple.WebKit.*` 256 MiB、动态池 `0x5c000000` 起 2624 MiB。
3. **Metal IOSurface 显式缓存同步修复**（`drivers/PongMetal/NativeBridgeMetalFrontend.mm` + `userland/ui_compat18.c`，`a1a2621`）：
   - 修复旧 `userdata` 内 `PongAdrenoMetal.bundle` 缺少 `-[NBTexture backingBuffer]` 导致 `syncActiveImports` 退化为全窗口刷缓存的问题；通过 `ui_compat18.c` 补丁在 `NBCommandBuffer` 提交/完成路径调用 `tu_darwin_sync_host_batch`，实测 `[gpu cache]` 单次提交刷写量下降 **5.0×**（`279.3 → 56.4 MiB/submit`，`8.41 → 2.61 ms/submit`）。
   - 同时由 root 守护进程（`usermanagerd` / `wifid`）向 `kern.exec_inject` 追加 `com.apple.WebKit.GPU`（实测 `rc=0`），避免 `WebKit.GPU` 掉回全窗口同步（此前单次 `cpu_sync_us=940 ms + acquire_us=997 ms`）。
4. **XNU 开发版调试看门狗精确启动参数**（`board.toml`，直接从 `mach.development.pong` 符号表核对）：
   - `interrupt-masked-debug-mode=0`（注意是**连字符**，下划线拼写会被 XNU 静默忽略）—— 消除 625 µs 关中断 panic。
   - `sched_preemption_disable_debug_mode=0`（注意是**下划线**）—— 消除重帧触发的抢占超时 debug panic。
5. **`IOSurface` 导入 OOM 清理重试**（`drivers/PongMetal/NativeBridgeMetalFrontend.mm` `surfaceBuffer()` + `userland/ui_compat18.c`）：
   - 原 `surfaceBuffer()` 遗漏 `trimOnDeviceMemoryFailure()`；实机 `render5` 日志已捕获 `backboardd` 导入 `1800×2880` surface 报 `no-copy buffer: OutOfMemory(Device)` 并通过 `native_bridge_metal_release_idle_imports()` 重试当场救回（`retry=1 ok=1`）。
6. **GPU 频率档位**：
   - `board.toml` 默认设为 `pong_gpu_lock_max=0`、`pong_gpu_pwrlevel=4`（710 MHz / `DDR=10` `12.48 GB/s` / 常态 `NOM 0xe0` 电压，比原 `level=5` 的 `8.17 GB/s` 内存带宽高 53% 且避开 `level=0` 900 MHz `TURBO_L1` 持续高压）。

## 3. 尚未解决的核心问题与精确排查线索

以下问题均已通过多轮串口日志确认事实边界，接手者可直接从结论切入：

### 问题 A：`render3b`–`render6` 在开机 3.5–4.5 分钟出现 `281.7 ms` GPU 突刺与白屏（默认已关闭触发项）

- **现象**：在引入 `fb_beat=0` 与 `scanout_opaque` 跳过每帧 82 MiB `dc civac` 后，峰值帧率由 21 FPS 提升至 **67 FPS**（驱动耗时 `1.65–3.35 ms`），但实机在开机 3.5–4.5 分钟后（即使停留在「设置」界面未打开 Safari），`backboardd`（`pid=42`）会突发完全一致的 `gpu_us=281.7 ms` / `603 ms` / `2200 ms` 硬件执行卡顿，随后 `MiniIOMobileFramebuffer` 报 `GPU surface incomplete after 500 ms` 并白屏。
- **已排除的假设**：
  - 不是内核 panic（两个看门狗关闭后全程 0 panic，内核串口持续存活）。
  - 不是 900 MHz 过热降频（`render6` 降至 `level=4` 710 MHz 仍在第 3.5 分钟复现逐毫秒相同的 `gpu_us=281712 us`）。
  - 在没有这两项实验优化的 `render1`（run `47310475626`）上未出现过此问题。
- **当前处理**：默认分支已将 `scanout_opaque` 零回刷收归为可选启动参数 **`pong_scanout_opt=1`**（默认关闭），并恢复默认 `fb_beat=1`（`board.toml` 中已注释留存）。
- **建议下一步**：将 `fb_beat=0` 与 `pong_scanout_opt=1` **拆开单测二分**，定位究竟是哪一项（或 `metal_cb_commit_hook` / `metal_cb_finish_hook` 并发修改 `NBBuffer.wrapped` 的竞态）导致 3.5 分钟后的 `281.7 ms` 硬件卡顿。

### 问题 B：Safari 网页（如 `cn.bing.com`）分块暗灰/纯黑矩形瓦片 + `WebKit.GPU` 684 MB Jetsam 白屏

- **现象**：
  1. 打开 `cn.bing.com` 时，部分 `1024×1024` / `776×1024` WebKit 瓦片呈现锐利矩形边界的纯黑/暗灰，或叠加半透明灰罩。
  2. 持续浏览 10–60 秒后，`com.apple.WebKit.GPU` 频繁触及 **684 MB** `JETSAM_REASON_MEMORY_HIGHWATER` 被强杀，导致 Safari 页面瞬间白屏重载。
- **已查明的根因线索**：
  1. **`MiniIOSurface.cpp` 内存生命周期缺陷**（位于 `patches/xnu-ipados18/0001-pong-darwin24.patch`）：
     - `kSurfaceMethodSetPurgeable` 仅把状态写入结构体整数，**从未真正将 volatile 表面设为 `VM_PURGABLE_VOLATILE` 或回收页**，导致 WebKit `IOSurfacePool` 里的闲置瓦片全部计入物理常驻内存。
     - **Selector 44（`IOSurfaceSetOwnershipIdentity`，4 scalars in）未实现**（返回 `kIOReturnUnsupported`），`WebKit.GPU` 无法把为网页分配的瓦片 IOSurface 内存账本转交给 `WebKit.WebContent`。
  2. **`surfaceBuffer()` 缺少 OOM 重试**：已修复（见第 2 节第 5 条），但尚未在稳定 `fb_beat=1` 配置下与 `com.apple.WebKit.GPU` 注入一起完整测过 `cn.bing.com`。
- **建议下一步**：
  1. 在稳定默认配置下加上启动参数 `pong_surf_diag=1`，抓取 `backboardd` 与 `com.apple.WebKit.GPU` 两端的 `Pong SurfDiag` / `Pong SurfFail` / `Pong MemDiag[WebKit.GPU]` 日志，确认 684 MB 是 `MTLDevice.currentAllocatedSize` 还是 `IOSurface` 堆积，以及黑/灰瓦片的实际像素值。
  2. 在 `MiniIOSurface.cpp` 中补齐 `kSurfaceMethodSetPurgeable` 的真可清除/回收语义及 selector 44。

### 问题 C：Turnip GMEM（`pong_gmem=1`）红蓝通道高频闪烁

- **现象**：传入 `pong_gmem=1`（将 `TU_DEBUG` 从 `sysmem,nocb` 改为 `nocb` 解锁 Adreno 730 2 MiB 片上 GMEM）后，系统流畅度提升，但桌面图标与界面出现剧烈红蓝通道高频频闪。
- **原因**：当前 `userdata`（run `46603935169`）里的 `libvulkan_freedreno.dylib` 在 GMEM 与线性 BGRA sysmem 混用路径上存在通道 swizzle/resolve 问题。
- **当前处理**：默认保持 `pong_gmem=0`（`sysmem,nocb`），色彩完全正常。需要重构/更新 Turnip 后再重新验证 GMEM。

### 问题 D：其余未适配外设与次要已知问题

- **音频（4× CS35L41）**：`pong_audio=0`，需将 `PongAudio` 的 TFA9873 编解码层替换为 liuqin 的 4 颗 CS35L41。
- **蓝牙（QCA6490 BT）**：原厂固件已在加密固件 release 中，驱动尚未接入。
- **App Store / 天气白屏或纯蓝页**：已确认非字体缺失，而是未激活设备无法连接 Apple FairPlay / Storefront / WeatherKit 云端服务的正常空页面表现。
- **`cameracaptured` 27 MB Jetsam 循环**与 **`AegirPoster` 启动后 `SIGABRT`**：非阻塞问题，可后续按需排查。
- **Wi-Fi 偶发 WPA 握手超时**：极少数冷启动关联后可能停在 `169.254.x.x`（0 rx），在设置里开关一次 Wi-Fi 即可恢复；SPI 141 DesignWare MSI 尚未完全替代轮询。

## 4. 接手者快速迭代提示

- **永远不要用 `fastboot flash boot` 测日常内核**，只用 `fastboot boot <img路径>`。
- **改过任何 `patches/xnu-ipados18/*.patch` 后必跑**：
  ```sh
  python3 scripts/check-xnu-patches.py
  ```
- **改过任何 boot 镜像内的 FAT payload / boot-args / dylib 后必跑**：
  ```sh
  python3 scripts/check-pongfat-crc.py --fix <img路径>
  python3 scripts/check-pongfat-crc.py <img路径>
  ```
- **三种 CI 节奏**：
  1. 只改 `userland/ui_compat18.c` → 跑 `.github/workflows/build-ui.yml`（~35 秒）。
  2. 改内核/驱动/boot-args 且沿用平板已刷 `userdata` → 跑 `package.yml` 并填 `reuse_userdata_run=46603935169`（~35–45 分钟）。
  3. 改 `drivers/PongMetal/`（位于 `userdata` 卷内 `PongAdrenoMetal.bundle`）或重刷系统卷 → 跑完整 `package.yml`（不填 `reuse_userdata_run`）。
