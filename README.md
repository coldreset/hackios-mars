<p align="center">
  <a href="https://github.com/coldreset/hackios-mars">
    <img src="docs/assets/banner.svg" alt="HakiOS Mars · 小米 11 Pro（mars）" width="100%">
  </a>
</p>

<h1 align="center">HakiOS Mars · 小米 11 Pro（mars）</h1>

<p align="center">
  在小米 11 Pro 上运行 XNU 与 Darwin / iOS 16.5 用户态的研究向移植<br>
  当前预览标签：<b>v0.11-mars-preview</b><br>
  由 <a href="https://github.com/coldreset">coldreset</a> 维护 · 基于 <a href="https://github.com/oosexgang/hakios-xnu-kernel">HakiOS 上游</a>
</p>

> **预览状态与边界**
>
> 这是研究性的预览版，不是日常可用的手机系统。这里只描述已进入公开源码、且有对应证据的功能或试验进展；尚未形成可用功能的开发内容不作为产品功能交付。完整系统需要你使用自己持有的兼容设备、固件和 Darwin 文件自行准备。v0.11 已支持 4G/LTE 原生识别、蜂窝上网（27 MB+）、`QMI_IMS_DCM 770` `TLV 0x02` 修复、`PDP_ACTIVATE_IND` 闭环、`IMSA REGISTERING` 状态迁移、`PM8350C` 手电筒与 JPEG 秒拍；仓库与发行附件不分发 Apple 系统文件、IPSW、App Store 内容、厂商固件或密钥。
>
> 本项目与 Apple、小米、高通没有关联，也不提供绕过激活、DRM 或设备锁的工具。

## 当前进度

| 模块 | 状态 | 说明 |
|---|---|---|
| 启动与显示 | ✅ 已启动 | 内核与 Darwin 桌面可正常启动显示 |
| 图形（GPU） | 🟡 部分可用 | Adreno 660 与 Mesa/GLES 可绘制，已启用 IFPC 帧间断电（`adreno_ifpc=1`），长时稳定性待验 |
| 触摸 | 🟡 部分可用 | ST FTM5 点按与拖动可用，多任务手势待打磨 |
| CPU | 🟡 调频 + PSCI C4 已通 | 调频可用，`psci_idle=1` 实测 `cpu1..6`（`phys=0x600..0x100`）`684,664` 次（`t27`）/`567,309` 次（`t45`）`0x40000004` 断电休眠（`err=0 last=0`）；`phys=0x000` 在 `bootcpu=7` 下由 `xnuloader` 刻意保留给 loader（USB/日志），非枚举缺陷；整机热调度待补 |
| 电池与温度 | 🟡 已接系统电量 | ADSP `HakiosBattery` 已上报电量/充电/温度至状态栏；已启用 GPU IFPC、Wi-Fi STA PS 与 PSCI C4 休眠，自动熄屏（`hw.backlight.power`）待补 |
| Wi-Fi | 🟡 日常 WPA2 可用 | `t43`（`hakiospcie_wifi=24`）实连新 `wifi/lx`（RX 补槽重试/256 槽 TX 预留/原子唤醒）：`en0` `-22~-26 dBm`、25 条真实 TCP/HTTPS 连接、`72` 条统计、`base rtt 11 ms`、零错误零 SMMU 报错（`t45` 60 s 周期 3 轮平稳：`6,231/8,192` 槽位、`tx_defer=0`、`short_events=0`、`retried=0`；大流量压测待补）；缺 WPA3/AWDL/热点 |
| 蓝牙 | 🟡 双向配对与音箱连接已通 | `bt_h4bc=1` 下扫描、本机名（`“HakiOS Mars”`）、反向配对与正向配对均已打通：`t63`/`t64` 定位到缺 `com.apple.mediaremoted` 导致 `BTAvrcp` 崩溃及配对前抢先触发 `BluetoothErrorKey=158` 弹窗挡住原厂配对框；`t65` 在 `LaunchDaemons` 补齐 `com.apple.mediaremoted`、`com.apple.BTServer.{avrcp,le,map,pbap}` 与 `com.apple.bluetoothuiservice` 后，`BTAvrcp`/`Music`/`MobileTimer` 零崩溃，**iOS 主动发起手机配对正常弹出原厂 6 位配对码并配对成功**（零自动跳过），**蓝牙音箱也完成 Just Works 配对、密钥生成（`<0x18:4`）与链路加密（`<0x8:0`）且零错误弹窗**（`tx=343 rx=658 td=0 rd=0`）；蓝牙 A2DP 音频路由与 UART 提速（当前 `115200`）待接通 |
| 音频 | 🟡 播放、录音与录像音轨已通 | 扬声器、语音备忘录与 `mic=4` 连续录音已通；已修复 `mic_dev_open`/`mic_dev_close` 原子无锁死锁（`t40` `IMG_0001.MOV` 录制期间 `35.92 s` 实时 `mic=4` 音轨 `peak 5567`、`0` 短读），通话音频未完成 |
| 蜂窝数据（4G/LTE） | ✅ RAM 已通 | `pdp_netd` 实测 27 MB+ 流量，已补齐 `State://`/`ServiceOrder` 与自动清理 |
| 蜂窝识别与信号 | ✅ RAM 已通 | `CommCenter` 原生识别 4G/`460-11`/4 格/NITZ |
| VoLTE / IMS | 🟡 `0x20`/`0x23` 均 `REGISTERING` | `IMSA 0x20` 已从 `12=0`（带错误 TLV）变为 `12=1`（清错）；未到 `REGISTERED` |
| 通话与短信 | 🟡 只读已通 | `WMS 0x31`（GW `NV`/`UIM`）、`0x34` 与 `VOICE 0x41` 均回 `error=0`，业务未接通 |
| 相机（主摄） | ✅ JPEG 可用 | `4032×3024` JPEG 编码约 111 ms，对焦正常 |
| 相机（副摄） | ✅ 三摄 + 弧形变焦已通 | 弧形转盘、超广/2.2× 长焦实拍 JPEG（`1.39/1.95 MB`）与前摄自动隐藏均已实测；后摄独立拍照闪光灯 `t46` 实测通过（预闪 `400/1000` `331 ms` → 主闪 `1000/1000` `502 ms` → 即灭 `0`）；前摄 Retina 白闪视觉复核待补 |
| 相机（录像） | ✅ 1080p H.264 `.MOV` 已通 | 修复 `hakios.mic.c` 死锁后，`t40` 在 `mic=4`+`haptic=5`+`psci_idle=1` 下实测 `IMG_0001.MOV`（`6.21 MB` `ftypqt  `）+ 封面 JPEG + 缩略图（`total=4`）及 `00:00:08` 计时预览（已同步 `AK7314` 对焦驱动修复 `t23`–`t40` 增量构建树漂移导致的 `1×` 失焦；`t41` 扫焦 11 步停在 `336`，`IMG_0001.MOV` `4.45 MB`；录像期按原厂保留 `0.5 | 1× | 2` 变焦条） |
| 手电筒 | ✅ 全链路已通 | `PM8350C` `AVFlashlight` 100%/25%/关验证通过 |
| 存储 | 🟡 部分可用 | 支持 RAM 启动与数据卷测试，刷机需谨慎 |
| 按键与振动 | ✅ 按键与 AW8697 系统触感已通 | 电源/音量键、关机修复与 `haptic=5` 系统 `Actuator` 联动（45 ms 冷却、长按循环波形 11、线性增益 `0x50..0x80`；`t40` 实测 `ready taps=3 loops=5 cool=5 last_peak=900`，见 [振动文档](docs/haptic-mars.md)）已通 |
| 传感器 / GPS / NFC | ⚪ 未完成 | 已完成只读硬件核查（见 [传感/定位/NFC 文档](docs/sensors-gps-nfc-mars.md)）：`pil_slpi_region@89a00000` 与 ADSP 无重叠、NFC 为 `/dev/nq-nci`、GNSS 走 MPSS `gnss` 通道 14；驱动未实现 |
| 应用兼容 | ⚪ 受限 | App Store 受 FairPlay 限制，仅限未加密 IPA 调试 |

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
    NET -.->|尚未完整接通| MEDIA
```

图中的虚线表示目标关系，不是已验收的电话或媒体链路。各层实际承担的工作如下：

| 层次 | 主要组成 | 在本仓库中的位置 | 当前边界 |
|---|---|---|---|
| 引导与镜像 | ABL fastboot、U-Boot、HakiOS loader、启动镜像打包 | `xnuloader/`、`devices/mars/`、发行附件 | `xnu4.img` 用于 ABL 刷写；开发者也可经 loader 运行本地内核载荷。两种方式不要混淆 |
| 内核核心 | Apple XNU 8796.121.2、HakiOS 补丁与新增内核文件 | `xnu/`、内核源码与 `hakios-kernel` | 内核可启动不等于用户态、电话栈或全部驱动均可用 |
| 设备驱动 | 显示与触摸、GPU、相机及 ISP 帧流、Wi‑Fi、蓝牙、基带、电源与音频等 | `drivers/`、`devices/mars/` 与设备/SoC 配置 | 各驱动成熟度不同，以进度表为准；未完成的调试改动不属于本预览 |
| Darwin 用户态 | launchd 作业、图形与媒体服务、系统守护进程及 HakiOS 适配库 | `userland/`；实际运行的系统文件由使用者从自己的 IPSW 准备 | 不随发行附件分发。相机调色修正位于 `userland/src/camera_device.c` 与 `tools/camtuning.py`，必须重建用户态镜像才生效 |
| 相机与手电筒通路 | 传感器/ISP 帧流经 `/dev/hakios-camera` 与 `libhakios.media.dylib` 交给原厂 Camera.app；手电筒经 `/dev/hakios-torch` 驱动 `PM8350C` | `drivers/camera/`、`userland/src/camera_device.c`、`inject_media.c` | 主摄默认 JPEG 秒拍（~111 ms）与 AK7314 对焦已通；手电筒 `AVFlashlight` 全链路（100%/25%/关）已通；三摄 `0.5×/1×/2×` 实时切换、原厂弧形 `0.5×–10×` 变焦转盘（直接横滑/双指捏合/滞回切镜头）、前摄自动隐藏、`ExposureBias` 曝光补偿、动态焦距/光圈/像元元数据与超广/长焦实拍 JPEG（`1.39 MB` / 编码 `103 ms`）已通；后摄独立拍照闪光灯（`t46` 预闪 `400/1000` → 主闪 `1000/1000` → 即灭 `0`）与录像内嵌 `mic=4` 实时音轨（`t40`/`t41`）已实测通过，前摄 Retina 白闪视觉复核待补，原厂 `Camera.app` 1080p H.264（`'avc1'`）`.MOV` 录像已打通（OpenH264 v2.5.0 可选链接 `userland/src/vt_h264_encoder.c`，无麦克风时替换 `BWAudioSourceNode` 异常 41 MB 静音缓冲为 `940` 采样干净静音，实测 `IMG_0001.MOV` `5,703,255 B` `ftypqt  ` + 缩略图 + 全屏预览，并隐藏录像期间重新弹出的原生 `1×` 钮）；高电流硬件频闪、HEVC 提速与前摄 Retina 白闪快门帧视觉复核未完成，见[相机文档](docs/camera-mars.md) |
| 网络与电话 | Wi‑Fi、蓝牙、蜂窝基带（QBB/IPA v4.9）及 `pdp_netd` 等上层服务 | `drivers/wifi/`、`drivers/modem/`、`userland/src/pdp_netd.m` | Wi‑Fi 日常 WPA2 可用；蓝牙双向配对与音箱加密连接已通（A2DP 音频路由与 UART 提速待补）；蜂窝已在 RAM 中打通 `4G/LTE` 原生识别、27 MB+ 数据上网、`IMS PDN`/`linklocal`（`mux=2` IPv6 + 双 P-CSCF + `MTU=1432`）、`QMI_IMS_DCM`（服务 `770`）全套 `0x23/0x34/0x2e/0x20/0x33` 握手（已回 `PDP_ID=21`）与 `WMS 0x31` 只读计数；已把原生 `mux=2`（`linklocal`）IPv6 桥接回 `PDP_ACTIVATE_IND`（`iplen=38 -> 0`），基带随后立即上报 `IMSA 0x23` **`REGISTERING`**（`11=1, 13=1, 10=-1, s12=[]`，T117–121 5/5 吻合 `0x20`/`0x33` 竞态）；Android `/proc/net/dev` 已证实 `rmnet_data1` 仅过 6/12 个包（SIP/RTP 全在基带内完成，无需 AP `IPA mux=2` 转发）；T117–125d 12/12 吻合 `0x20`/`0x33` 竞态（`MCFG` 恒在 `+10,158 ms`，`0x33` 恒在其后 `+890 ms`），且 `IMSA 0x20` 已证实从 `12=0` 升至 `12=1 REGISTERING` 并清除错误 `TLV 0x11`；已补齐 `770`/`MCFG` `t_ms` 打点以排查竞态；尚未到达 `REGISTERED`（`11=2`），`fPdpId=0`、`vsid=0x11C05000` 通话音频与短信未闭环 |
| 电源、温度与音频 | 调频与遥测驱动、电池/充电状态、CS35L41 与声音驱动 | `drivers/power/`、`drivers/audio/` 等 | 原厂语音备忘录的真实录音、停止保存、回放及重启取回有上述实机记录；其他媒体、通话上下行、长期稳定性和听感未完成系统验收。能读数和能编译不等于热管理、充电管理或音频通路全面完成；尚无证据支持“发热已解决” |
| 发行资料 | 内核、校验和、使用说明（具体附件以各发行版本为准） | GitHub Releases | 只含可公开再分发的本仓库构建产物；不含 Apple 文件、厂商固件、私钥或设备私有数据 |

这个分层也说明了常见误区：**状态栏里出现运营商名称，甚至能看到蜂窝设置页面，只能证明界面显示了相应文字，不能证明基带已注册、SIM 已鉴权或电话数据面已接通。** 同理，内核中链接了某个驱动、主机上通过模拟测试、真机只看到静态界面，都不应被写成对应功能已经可用。

## 发行附件

各预览版附件仅包含本仓库构建产物（如独立内核 `hakios-kernel`、`README-FLASH.md`、`SHA256SUMS`），**不包含** Apple 系统文件、IPSW、厂商固件、私钥或用户态镜像。

> **注意**：`hakios-kernel` 是 Mach-O 内核载荷，**不是**可直接 `fastboot flash boot` 刷入的通用刷机包。用户态改动（如 `pdp_netd`、相机默认 JPEG、Carrier Bundles `chown`）需按 `userland/` 流程自行重建镜像后才生效。

| 版本 | 核心内容 | 发布状态 |
|---|---|---|
| **`v0.11-mars-preview`** | `770` `TLV 0x02` 修复、`PDP_ACTIVATE_IND` 闭环、`IMSA 0x20/0x23 REGISTERING`、`State://` 修复与 `t_ms` 打点（`27.5 MB` 蜂窝流量） | 已发布（预发布） |
| **`v0.10-mars-preview`** | `IMS`/`IMSA` 服务发现、门控 `modem_ims_pdn=1`（`mux=2`）、`chown(501,501)` 与 `pdp_ip0 Link` | [当前预发行](https://github.com/coldreset/hackios-mars/releases/tag/v0.10-mars-preview) |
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

- **不是完整原生手机系统**：VoLTE 语音、短彩信、蓝牙音频、录像真实麦克风音轨与长时稳定性仍有实质缺口。
- **蜂窝数据与 4G 识别已通，但通话/短信未闭环**：`v0.10` 在 RAM 试验中已跑通 27 MB+ 真实流量（`pdp_netd`）、`CommCenter` 原生 4G/`460-11`/4 格/NITZ，以及 `mux=2` 专用 `IMS PDN`（真实 IPv6 + 双 P-CSCF + `MTU=1432`）。**尚待解决**：`CommCenter` 原生激活 `fPdpId=0`（T103–T106 确认每 12 秒 `QMI_DMS_SET_OPERATING_MODE(RESET=4)` 循环触发 `Radio Reset` 清空 `kDataContextBB`，返回 `QMI_ERR_NO_EFFECT` 亦未终止；`AttachAPN` 停在 `Pushing`；`pdp_netd` 在 Trial 110 补齐 `State:/`/`Setup:/` 键后 `State://` 缺键报错已归零）、`IMSA` SIP 注册（T111/T112 单变量对照已确认：在严格状态门控 `r0=8 srad=8 net=2` + `IMS/IMSA` 已绑定条件下，无论是否开启服务 `770`，`APN=ims` 均仍回 `rsn=1 vt=9 vc=1` 且未发 `0x20 PDP_ACTIVATE`）、语音通话、短信与 eSIM；仅在电信 `46011` 单卡实测。
- **不是通用刷机包或安装器**：请优先使用纯内存（RAM）模式启动测试；任何刷写前务必备份原厂 `boot_a` / `boot_b`。
- **发热与卡顿未解决**：CPU 调频与 TSENS 读数可用，但尚无成熟的整机调度与热管理。
- **相机仍未完整**：主摄默认 JPEG 拍照约 111 ms 已通、手电筒 `PM8350C` 全链路已通；软件 HEVC 编码仍约 10–15 秒，三摄 `0.5×/1×/2×` 实时切换与 1080p H.264 `.MOV` 静音录像（`~13 fps`）已通；录像麦克风音轨、30 fps 提速、夜景与人像模式未完成。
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
