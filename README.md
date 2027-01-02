<p align="center">
  <a href="https://github.com/coldreset/hackios-mars">
    <img src="docs/assets/banner.svg" alt="HakiOS Mars · 小米 11 Pro（mars）" width="100%">
  </a>
</p>

<h1 align="center">HakiOS Mars · 小米 11 Pro（mars）</h1>

<p align="center">
  在小米 11 Pro 上运行 XNU 与 Darwin / iOS 16.5 用户态的研究向移植<br>
  当前预览标签：<b>v0.12-mars-preview</b><br>
  由 <a href="https://github.com/coldreset">coldreset</a> 维护 · 基于 <a href="https://github.com/oosexgang/hakios-xnu-kernel">HakiOS 上游</a>
</p>

> **预览状态与边界**
>
> 这是研究性的预览版，不是日常可用的手机系统。这里只描述已进入公开源码、且有对应证据的功能或试验进展；尚未形成可用功能的开发内容不作为产品功能交付。完整系统需要你使用自己持有的兼容设备、固件和 Darwin 文件自行准备。v0.12 在此前 4G/LTE 蜂窝数据、三摄+对焦+1080p H.264 录像+闪光灯/手电筒、线性马达震动与日常 WPA2 Wi-Fi 的基础上，完整打通蓝牙全链路（扫描、本机名、原厂双向 6 位 SSP 配对、音箱连接、控制中心路由与 `3 Mbps` 无卡顿 A2DP 音乐播放）；仓库与发行附件不分发 Apple 系统文件、IPSW、App Store 内容、厂商固件或密钥。
>
> 本项目与 Apple、小米、高通没有关联，也不提供绕过激活、DRM 或设备锁的工具。

## 当前进度

| 模块 | 状态 | 说明 |
|---|---|---|
| 启动与显示 | ✅ 已可用 | 可正常启动进入 120Hz iOS 桌面显示 |
| 亮度与背光 | ✅ 已可用 | 控制中心亮度滑块跟手拖动，支持屏幕原生硬件背光调光 |
| 图形（GPU） | ✅ 已可用 | Adreno 660 硬件加速渲染正常，支持帧间断电省电 |
| 触摸 | ✅ 已可用 | 多点触控、滑动、控制中心与捏合变焦可用；边缘手势待打磨 |
| CPU 调频与休眠 | ✅ 已可用 | 动态调频与 6 核深度休眠已通，日常功耗更低 |
| 电池与充电 | ✅ 已可用 | 系统状态栏正常显示电量百分比与充电状态 |
| 温度与温控 | ✅ 已可用 | 实时读取多路温度传感器，支持高温自动限频保护 |
| Wi-Fi（WPA2 / WPA3） | ✅ 已可用 | 日常 WPA2 与 WPA3（SAE + PMF）均已真机连网并通过真实 HTTPS 流量验证 |
| 个人热点 / AWDL | ⚪ 未完成 | 个人热点与隔空投送（AWDL）尚未实现 |
| 蓝牙（配对与音乐） | ✅ 已可用 | 支持扫描、本机名、双向 6 位码配对、控制中心音频路由与流畅蓝牙音乐播放 |
| 蓝牙通话 | ⚪ 未完成 | 需等 VoLTE 语音通话通路打通后再接入 |
| 扬声器 | ✅ 已可用 | 双扬声器立体声正常播放铃声与媒体音频 |
| 麦克风录音 | ✅ 已可用 | 语音备忘录与录像实时收音已通，录像音轨流畅无明显卡顿 |
| 蜂窝数据（4G/LTE） | ✅ RAM 已通 | 纯 RAM 启动下可正常通过 4G 流量上网 |
| 蜂窝识别与信号 | ✅ RAM 已通 | 原生识别 4G 运营商、4 格信号强度与网络自动对时 |
| VoLTE / IMS 注册 | 🟡 调试中 | 底层通道与初始化已通，但仍未完成运营商 IMS 注册，暂不能打 VoLTE 电话 |
| 语音通话 | 🟡 仅底层只读 | 仅打通基带只读查询，呼入呼出与通话声音尚未打通 |
| 短信（SMS） | 🟡 仅底层只读 | 仅能读取基础计数，短信收发业务尚未打通 |
| 相机拍照与三摄 | ✅ 已可用 | 主摄秒拍与自动对焦、超广角/主摄/长焦三摄切换、原生弧形变焦转盘均已可用 |
| 相机录像 | ✅ 已可用 | 支持 1080p H.264 录像与同步流畅收音，相册缩略图正常 |
| 闪光灯与手电筒 | ✅ 已可用 | 控制中心手电筒多档调光与后摄拍照闪光灯均已可用 |
| 存储与启动 | 🟡 纯 RAM 可用 | 支持纯 RAM 启动与只读/数据卷测试；持久化系统盘与刷机流程待完善 |
| 按键与振动 | ✅ 已可用 | 电源/音量键、正常关机与线性马达系统触感反馈均已可用 |
| 传感器（SLPI） | 🟡 底层已通 | 传感器协处理器已成功启动并打通内核通信；还差接入传感器配置文件，暂未在系统里生效 |
| GPS（定位） | 🟡 桥接就绪 | 内核搜星与 `QMI_PDS ↔ QMI_LOC` 桥接已就绪并实机验证零回归；待补齐用户态 `locationd` 注入后即可接入地图 |
| NFC | ⚪ 未完成 | 已确认硬件芯片与接口，驱动尚未实现 |
| 应用兼容 | ⚪ 受限 | 受苹果 FairPlay 加密限制，暂仅支持未加密测试应用 |

> 仅在电信 `46011` 单卡完成蜂窝实测，其余国内运营商保留官方配置包。详细试验数据、技术参数与提交记录见 [更新日志](CHANGELOG.md)、[蜂窝文档](docs/cellular-mars.md)、[相机文档](docs/camera-mars.md) 和 [振动文档](docs/haptic-mars.md)。

## 系统架构

HakiOS 不是一个把 Android 应用搬到另一套内核上的兼容层，而是让 Darwin 内核直接驱动手机的显示、输入、存储和各类外设。下面的图按**公开预览版实际交付的边界**画出启动、内核、用户态和外设之间的关系：

```mermaid
flowchart TB
    subgraph BOOT[引导与交付层]
        ABL[ABL fastboot] --> UBOOT[U-Boot 与 HakiOS loader]
        UBOOT --> KERNEL[XNU 8796.121.2 与 HakiOS 补丁]
    end

    subgraph KERNELSPACE[内核空间]
        KERNEL --> CORE[Mach / BSD / IOKit]
        CORE --> DISPLAY[显示、触摸与帧缓冲]
        CORE --> GPU[Adreno GPU 与 Mesa / OpenGL ES]
        CORE --> CAMERA[四摄驱动与 /dev/hakios-camera]
        CORE --> NET[Wi-Fi、蓝牙与基带驱动]
        CORE --> POWER[CPU 调频、电池与温度读数]
        CORE --> AUDIO[音频驱动]
    end

    subgraph USERSPACE[Darwin 用户态：需自行准备并构建]
        LAUNCHD[launchd 与后台服务]
        GRAPHICS[WindowServer / backboardd]
        MEDIA[mediaserverd / Camera.app]
        GLUE[系统服务与 libhakios 适配库]
        LAUNCHD --> GRAPHICS
        LAUNCHD --> MEDIA
        GRAPHICS --> GLUE
        MEDIA --> GLUE
    end

    CORE --> LAUNCHD
    CAMERA -->|帧流| GLUE
    GLUE -->|显示与图形服务| DISPLAY
    GLUE -->|渲染请求| GPU
    NET -.->|蓝牙音频已通 / VoLTE 语音待闭环| MEDIA
```

图中的虚线表示目标关系，不是已验收的电话或媒体链路。各层实际承担的工作如下：

| 层次 | 主要组成 | 在本仓库中的位置 | 当前边界 |
|---|---|---|---|
| 引导与镜像 | ABL fastboot、U-Boot、HakiOS loader、启动镜像打包 | `xnuloader/`、`devices/mars/`、发行附件 | `xnu4.img` 用于 ABL 刷写；开发者也可经 loader 运行本地内核载荷。两种方式不要混淆 |
| 内核核心 | Apple XNU 8796.121.2、HakiOS 补丁与新增内核文件 | `xnu/`、内核源码与 `hakios-kernel` | 内核可启动不等于用户态、电话栈或全部驱动均可用 |
| 设备驱动 | 显示与触摸、GPU、相机及 ISP 帧流、Wi‑Fi、蓝牙、基带、电源与音频等 | `drivers/`、`devices/mars/` 与设备/SoC 配置 | 各驱动成熟度不同，以进度表为准；未完成的调试改动不属于本预览 |
| Darwin 用户态 | launchd 作业、图形与媒体服务、系统守护进程及 HakiOS 适配库 | `userland/`；实际运行的系统文件由使用者从自己的 IPSW 准备 | 不随发行附件分发。相机调色修正位于 `userland/src/camera_device.c` 与 `tools/camtuning.py`，必须重建用户态镜像才生效 |
| 相机与手电筒通路 | 传感器/ISP 帧流经 `/dev/hakios-camera` 与 `libhakios.media.dylib` 交给原厂 Camera.app；手电筒经 `/dev/hakios-torch` 驱动 `PM8350C` | `drivers/camera/`、`userland/src/camera_device.c`、`inject_media.c`、`vt_h264_encoder.c` | 主摄默认 JPEG 秒拍（~111 ms）与 `AK7314` 自动对焦、三摄 `0.5×/1×/2×` 实时切换与原厂弧形变焦转盘、1080p H.264 `.MOV` 录像（含 `t115` 修复后流畅实时 `mic=4` 音轨与封面/缩略图）、`PM8350C` 手电筒与后摄拍照闪光灯均已实测通过；OpenH264 30 fps / HEVC 提速、前摄 Retina 白闪视觉复核与高电流硬件频闪待补，详见[相机文档](docs/camera-mars.md) |
| 网络与电话 | Wi‑Fi（`wifi/lx`）、蓝牙（H4BC + 3 Mbps UART + `BTAudioHALPlugin`）、蜂窝基带（QBB/IPA v4.9）及 `pdp_netd` | `drivers/wifi/`、`drivers/bluetooth/`、`drivers/modem/`、`userland/src/pdp_netd.m` | 日常 WPA2 与 WPA3-SAE/PMF Wi-Fi（`t163` 实测 `5,263` TX / `6,231` RX、49 条非零双向 HTTPS）、蓝牙全链路（扫描/双向 6 位 SSP 配对/音箱/3 Mbps A2DP 音乐）、4G/LTE 原生识别与 27 MB+ 数据上网均已打通；`ad6136d8` 已消除 `CommCenter` 12 s `RESET(4)` 循环（`reset_blk 11→1`）并打通 `profile 2 "IMS"` `s20=e0 → nd=1 → DCM IND 0x20`，但 `IMSA` 尚未 `REGISTERED`；个人热点/AWDL、VoLTE 通话与音路（`vsid=0x11C05000`）、蓝牙通话与短信业务未闭环，详见[蜂窝文档](docs/cellular-mars.md)与[更新日志](CHANGELOG.md) |
| 电源、温度与音频 | 调频、PSCI C4 休眠、电池/温度遥测、双 CS35L41、麦克风、AW8697 振动与蓝牙 A2DP | `drivers/power/`、`drivers/audio/`、`drivers/haptic/`、`drivers/bluetooth/` | 双扬声器播放、`mic=4` 连续录音与修复后的流畅录像音轨、`3 Mbps` 蓝牙 A2DP 音乐播放、`AW8697` 系统触感、控制中心亮度滑块与原生 `K2_0A_MP` DSI DCS `0x51` 硬件背光（`bl_dcs=2`）、CPU DVFS + 6 核 PSCI C4 休眠与 GPU IFPC 均已实测通过；VoLTE 通话上下行音路与长时整机热调优仍未完成 |
| 发行资料 | 内核、校验和、使用说明（具体附件以各发行版本为准） | GitHub Releases | 只含可公开再分发的本仓库构建产物；不含 Apple 文件、厂商固件、私钥或设备私有数据 |

这个分层也说明了常见误区：**状态栏里出现运营商名称，甚至能看到蜂窝设置页面，只能证明界面显示了相应文字，不能证明基带已注册、SIM 已鉴权或电话数据面已接通。** 同理，内核中链接了某个驱动、主机上通过模拟测试、真机只看到静态界面，都不应被写成对应功能已经可用。

## 发行附件

各预览版附件仅包含本仓库构建产物（如独立内核 `hakios-kernel`、`README-FLASH.md`、`SHA256SUMS`），**不包含** Apple 系统文件、IPSW、厂商固件、私钥或用户态镜像。

> **注意**：`hakios-kernel` 是 Mach-O 内核载荷，**不是**可直接 `fastboot flash boot` 刷入的通用刷机包。用户态改动（如 `pdp_netd`、相机默认 JPEG、Carrier Bundles `chown`）需按 `userland/` 流程自行重建镜像后才生效。

| 版本 | 核心内容 | 发布状态 |
|---|---|---|
| **`main`（`v0.12` 后）** | 已消除 `CommCenter` 12 s `RESET(4)` 循环（`ad6136d8`）、修复控制中心亮度滑块（`392c3bdd`）、修复相机录像麦克风断流卡顿（`cff2adac`）、新增原生 `K2_0A_MP` AMOLED `DCS 0x51` 硬件背光（`d27cf778`，`bl_dcs=2`）、打通内核 GPS/GNSS `QMI_LOC` 引擎解锁与 1 Hz 搜星/NMEA 输出（`t157`，`modem_gps=1`，`lock=e0/0 start=e0 st=1 pos=53 nmea=51`）、**打通 WPA3-SAE + PMF（802.11w）Wi-Fi 真机上网**（`t163`，P-256 Dragonfly + `AES-128-CMAC` + `CARD_CAPABILITIES` bit 48/75，`5,263` TX / `6,231` RX / 49 条非零 HTTPS）、**打通 SLPI 传感器协处理器拉起、GLINK/QRTR 与 `QMI_SNS_CLIENT (9:12)` 双向回报**（`t165`/`t170`/`t172`，`slpi=1 gpu_zap_memory=0x8e71a000`，`boot_ms=169`，`qmi=4(e0) ind=4`）、新增 VoLTE opt-in 诊断与恢复开关（`modem_ims_nd`/`0x37`/`ev_full`/`ev_kick`/`dms_reset`/`nas_lte_only`）与安卓实机硬件基线核查（GPS/WPA3/SLPI/NFC） | [提交记录](https://github.com/coldreset/hackios-mars/commits/main) |
| **`v0.12-mars-preview`** | 蓝牙全链路（扫描 + 原厂 6 位双向配对 + 音箱连接 + `BTAudioHALPlugin` 控制中心路由 + `3 Mbps` 无卡顿 A2DP 播放）、WPA2 Wi-Fi 新 `wifi/lx`、AW8697 系统触感、后摄拍照闪光灯与 `mic=4` 录像音轨（累计包含此前全部已完成模块） | [当前预发行](https://github.com/coldreset/hackios-mars/releases/tag/v0.12-mars-preview) |
| `v0.11-mars-preview` | `770` `TLV 0x02` 修复、`PDP_ACTIVATE_IND` 闭环、`IMSA 0x20/0x23 REGISTERING`、`State://` 修复与 `t_ms` 打点（`27.5 MB` 蜂窝流量） | 历史预发行 |
| `v0.10-mars-preview` | `IMS`/`IMSA` 服务发现、门控 `modem_ims_pdn=1`（`mux=2`）、`chown(501,501)` 与 `pdp_ip0 Link` | 历史预发行 |
| `v0.9-mars-preview` | 提前临时 LTE-only（`CommCenter` 原生 4G/`460-11`/NITZ）、启用 `PM8350C` 手电筒 | 历史预发行 |
| `v0.8-mars-preview` | JPEG 拍照提速（~96×）、`dsp_ask_to_stop(2000)` 关机修复、真实 4 格信号桥接 | 历史预发行 |
| `v0.7-mars-preview` | 整合音频/平台/Wi-Fi/相机修复与 Trial 52–81 原生 4G LTE 数据面源码 | 历史预发行 |
| `v0.5` / `v0.6` | 语音备忘录录音修复 / 蜂窝 bring-up 阶段诊断归档 | 历史归档 |

详细技术记录与校验值见各 Release 页面与 [更新日志](CHANGELOG.md)。

## 源码构建的当前状态

仓库为 Linux 构建环境提供脚本并公开了驱动与用户态源码。`v0.10-mars-preview` 已通过 `tools/drivers-check.py`（95 files / 12 subsystems），但全新隔离树中直接重建仍缺少部分生成头及用户自备的 IPSW/固件输入；下列命令是开发入口，不是本预览已经验证通过的通用复现步骤。

```sh
git clone https://github.com/coldreset/hackios-mars.git
cd hackios-mars
python3 tools/hakios-config.py defconfig mars mini touch perf power
make kernel
```

用户态映像是独立的、较大的构建步骤。相机调色需要完整作业集及自行准备的 Darwin 16.5 IPSW；其接口和启动条件以发行说明为准。即使内核构建成功，也不等于用户态或相机软件已更新：

```sh
SYSTEM=1 GL=1 BTNATIVE=1 BTCOMPAT=1 BTBOOTSTRAP=1 make images
```

不同子系统的开关与固件准备方式不同；脚本发现缺少输入时会退出。不要将含有自己提取的 Apple 文件、厂商固件或设备标识的生成目录提交到仓库。

## 已知限制

- **不是完整原生手机系统**：VoLTE 语音通话、短彩信收发、蓝牙通话（HFP/SCO）、个人热点/AWDL、SLPI 传感器 SSC 读数与用户态桥接（SLPI 协处理器拉起与 GLINK 已通）、NFC、GPS 用户态 `locationd` 桥接（内核 `QMI_LOC` 1 Hz 搜星与 NMEA 已通）与 App Store（FairPlay）仍有实质缺口。
- **蜂窝数据与 4G 识别已通，但通话/短信未闭环**：纯 RAM 试验已跑通 27 MB+ 真实流量（`pdp_netd`）、`CommCenter` 原生 4G/`460-11`/4 格/NITZ、消除 12 s `RESET(4)` 循环（`ad6136d8`：`reset_blk 11→1, activations 11→2`）、`mux=2` 专用 `IMS PDN`（`profile 2 "IMS"` `s20=e0 → ip6=1 → nd=1 → DCM IND 0x20`，`MTU=1432`）以及 `IMSA 0x20/0x23 REGISTERING` 状态迁移。**尚待解决**：解决 `no20` 启动 `IPV6_PREFIX_UNAVAILABLE`（`v9:1`）、在 `HAS20` 下验证 `modem_ims_nd=2` 与 `modem_ipa_ul_fallback=0` 以绕开 `ipa_ul` 崩溃并让 `IMSA` 进入 `REGISTERED`（当前 `nd=0` 止于 `IMSA 808`，已验 `QMI IPA 0x37` `f37=e0`、`IMSS 5/0` 与 `DMS 0x2e` `dr=e0/e0`）、`CommCenter` 原生 `fPdpId=0`、语音通话（含 `vsid=0x11C05000` 音路）、短信业务与 eSIM；蜂窝仅在电信 `46011` 单卡实测。
- **不是通用刷机包或安装器**：请优先使用纯内存（RAM）模式启动测试；任何刷写前务必备份原厂 `boot_a` / `boot_b`。
- **功耗与热管理待进一步打磨**：已启用 CPU DVFS、6 核 PSCI C4 休眠、GPU IFPC、Wi-Fi STA PS 与原生 AMOLED `DCS 0x51` 硬件背光（`bl_dcs=2`，零像素缩放开销），但仍缺长时整机热调优与自动亮度传感器（SLPI ALS）。
- **相机仍有待完善项**：主摄 JPEG（~111 ms）、`AK7314` 对焦、三摄实时切换与弧形变焦、`PM8350C` 手电筒与后摄拍照闪光灯、1080p H.264 `.MOV` 录像（含 `mic=4` 实时音轨）均已实测通过；OpenH264 30 fps 提速、HEVC 编码提速、前摄 Retina 白闪视觉复核、夜景与人像模式待补。
- **文档与代码约定**：仓库入口与发行说明以中文维护，`docs/` 保留部分上游英文技术文档；遇到冲突时以当前源码、校验和与实机日志为准。

## 仓库结构

| 位置 | 内容 |
|---|---|
| `drivers/` | mars 与通用驱动 |
| `xnu/` | 针对 Apple 开源 XNU 的补丁和新增文件 |
| `xnuloader/` | 启动加载器 |
| `userland/` | 用户态组件、媒体与相机适配库、镜像构建 |
| `devices/mars/` | mars 设备配置与运行工具 |
| `tools/` | 配置、调色、固件处理及测试工具 |
| `docs/` | 移植历史和开发记录，包含上游英文资料 |
| `prebuilt/` | 由上游流程维护的预构建文件；本仓库发行版附件以对应 Release 为准 |

## 参与与许可

欢迎提交问题和聚焦的修改。公开提交应只含你有权发布的代码、中文或必要技术文档，不含 Apple 系统文件、厂商固件、密钥、密码、设备标识或账号凭据。实机结论请注明具体版本、启动模式、复现步骤以及是否为模拟测试。

- HakiOS 原创代码通常采用 MIT，见 [LICENSE](LICENSE)。
- XNU 修改与相关部分采用苹果公开源码许可证 APSL 2.0，见 [LICENSE.APSL](LICENSE.APSL)。
- 第三方组件与来源见 [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md)、[NOTICE](NOTICE) 与 [COMPLIANCE.md](COMPLIANCE.md)。
- 上游移植工作：[oosexgang/hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel)；Apple 开源 XNU：[apple-oss-distributions/xnu](https://github.com/apple-oss-distributions/xnu)。

问题与发行反馈：<https://github.com/coldreset/hackios-mars/issues>。
