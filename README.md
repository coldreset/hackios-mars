<p align="center">
  <a href="https://github.com/coldreset/hackios-mars">
    <img src="docs/assets/banner.svg" alt="HakiOS Mars · 小米 11 Pro（mars）" width="100%">
  </a>
</p>

<h1 align="center">HakiOS Mars · 小米 11 Pro（mars）</h1>

<p align="center">
  在小米 11 Pro 上运行 XNU 与 Darwin / iOS 16.5 用户态的研究向移植<br>
  当前预览标签：<b>v0.9-mars-preview</b><br>
  由 <a href="https://github.com/coldreset">coldreset</a> 维护 · 基于 <a href="https://github.com/oosexgang/hakios-xnu-kernel">HakiOS 上游</a>
</p>

> **预览状态与边界**
>
> 这是研究性的预览版，不是日常可用的手机系统。这里只描述已进入公开源码、且有对应证据的功能或试验进展；尚未形成可用功能的开发内容不作为产品功能交付。完整系统需要你使用自己持有的兼容设备、固件和 Darwin 文件自行准备。v0.9 合并了 `dsp_ask_to_stop(2000)` 关机修复、真实信号格桥接、`pdp_netd` 自动配网与清理、提前临时 LTE-only 偏好（使 `CommCenter` 原生识别 4G/LTE 与 `460-11`）、`PM8350C` 手电筒（`CONFIG_HAKIOS_TORCH=y`）、`IMS (0x12)`/`IMSA (0x21)` 服务发现与 Carrier Bundles 目录 `chown(501, 501)` 修复；仓库与发行附件不分发 Apple 系统文件、IPSW、App Store 内容、厂商固件或密钥。
>
> 本项目与 Apple、小米、高通没有关联，也不提供绕过激活、DRM 或设备锁的工具。

## 当前进度

| 模块 | 状态 | 说明 |
|---|---|---|
| 启动与显示 | 已实机启动 | HakiOS 内核与 Darwin 桌面曾在 mars 上运行；面板与图形输出已接通。启动耗时和个别启动阶段的稳定性仍应逐版复测 |
| 图形 | 部分可用 | Adreno 660 有硬件初始化与 Mesa / OpenGL ES 路径，桌面和部分界面由 GPU 绘制；刷新率、卡顿和长时间稳定性尚未完成系统验收 |
| 触摸 | 部分可用 | ST FTM5 触摸可点按和拖动；多任务手势仍较粗糙 |
| CPU | 部分可用 | 八核上线与频率切换有实机记录；完整负载调度、发热与功耗管理未完成 |
| 电池与温度 | 遥测有记录，管理未完成 | 电池电压、电流、温度或充电状态有实机读数记录；TSENS 温度读数不等于整机热管理。续航、充电控制、持续降频和发热治理不属于本预览承诺 |
| Wi-Fi | 部分可用 | QCA6490 的关联、DHCP、DNS 与 TCP 有历史验证；`80ea797a` 合入静态 PCIe 锁、ioctl 383、RSSI sysctl 与状态栏信号防抖；稳定性与长期使用未完成验收 |
| 蜂窝与电话 | 4G/LTE 原生识别与数据上网已通；`IMS` PDN 已拨通；通话/短信未完成 | 隔离 RAM 试验（Trial 52–100）中：`pdp_netd` 自动读取 `kern.hakios.cellular_*` 配置 `pdp_ip0`、默认路由与 `SCDynamicStore`（含 `Link` 状态）并实测 **27.18–27.6 MB** 真实系统流量（`geod`/`WeatherWidget`），关机前 `WDS 0x21` 自动清理；`dsp_ask_to_stop(2000)` 修复关机卡死（连续 `wrapper_exit=0`、`0` 次 IPA SMMU 报错）；`modem_nas_lte_only=1` 提前下发临时 `mode_pref=0x10`（`TLV 0x17=0`，不影响 Android NV）后，原厂 `CommCenter` 自主识别 `4G`、`kRatLTE`/`kLTE`、`460-11`、`attached=1`、`kNotRoaming`、`inHomeCountry=True` 与 NITZ 授时；`init.c` 补齐 `chown(501, 501)` 后 `Operator1Bundle.bundle` 正常指向 `46011`（`error=5` 归零）；QMI `WMS (0x05)`、`VOICE (0x09)`、`IMS (0x12)`（VoLTE/SMS-over-IMS/VT/UT=1）与 `IMSA (0x21)`（`TLV 0x10` 绑定）均返回 `error=0`，且 `mux=2` 专用 `IMS` PDN（`APN=ims`）成功拿到真实 IPv6、双 P-CSCF 与 `MTU=1432`（`WDS 0x21` 干净释放）。保留全部 4 家国内官方运营商（5 个 bundle 目录）与 12 条 `460*` 符号链接，**仅在电信 `46011` 单卡实测**。**尚未完成**：`CommCenter` 原生激活 `fPdpId=0`（仍报 `context is not assigned`）、`IMSA` SIP 注册（`st=0`；Trial 101 已通 `IMSA 0x22` 订阅并收到 `m=0x24` 主动推送与 `0x21` 能力位，确认需待 LTE 稳定后于 `t=60s` 发起 `modem_ims_pdn=1`）、VoLTE 通话、短信与 eSIM |
| 蓝牙 | 部分可用 | 有固件下载、冷启动、复位与地址回读记录；完整蓝牙音频、配对与系统界面未完成 |
| 音频 | 原厂语音备忘录有实机记录，整体音频未完成 | 在已安装的 Mars 候选上，用户从原厂入口录得 35 秒、回放为刚录的声音，正常重启后仍可取回；`e7073faf` 合入 CS35L41 升压控制修复（`0x21`）与电源/音量寄存器日志，`3a818d80` 补齐铃声与日常服务列表。仍不代表专业保真、长时间稳定性或全部媒体、通话音频已完成 |
| 相机与手电筒 | JPEG 拍照瞬时完成；手电筒全链路已通 | 主摄 `com.apple.camera.plist` 默认启用 JPEG（`4032×3024` 编码从 **10,622 ms** 降至 **111 ms**，约 **96×** 提速，渲染中位数 **546 ms**，AK7314 广角对焦已激活，已验证 `DCIM/100APPLE/` 写入真实 JFIF JPEG）；副摄 `OV13B10` 超广角（`1600×1200` ~33 fps）与 `OV08A10` 长焦（`3264×1836` ~33 fps）独立硬件抓帧已通，多摄注册已默认关闭门控预留；**手电筒（`PM8350C`，`CONFIG_HAKIOS_TORCH=y`）**：`torch=1` 只读探测、`torch=2` 125 mA 实机点亮 2 秒（物理确认）、`torch=3` `/dev/hakios-torch` 全链路 `torch_test`（`AVFlashlight → FigFlashlight → mediaserverd`：`100% → 25% → 0%`）全部通过。HEVC 编码仍约 10–15 秒；录像、慢动作与多摄 UI 切换未完成 |
| 存储 | 部分可用 | 用户态与数据卷涉及多个实验阶段；RAM 启动和写入分区是不同模式，不能把预览附件当作不会写入 `boot` 的镜像 |
| 按键与振动 | 部分可用 | `3a818d80` 合入音量/电源键与 PMIC 真关机修复（连同 UFS/`var_store` 偏移保护及 `xnuloader`/`select-system` 更新）；振动马达未作为本预览功能启用 |
| 传感器、GPS、NFC | 未完成 | 无本预览可用的完整实现 |
| 应用兼容 | 受限 | App Store 下载的应用受 FairPlay 保护；未加密 IPA 的侧载调试有记录，不代表商业应用兼容完整 |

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
| 相机数据通路 | 传感器/ISP 驱动产生帧，经 `/dev/hakios-camera` 与 HakiOS 媒体适配库 `libhakios.media.dylib` 交给原厂 `mediaserverd` 和 Camera.app | `drivers/` 的相机部分、`userland/` 的适配库与 `tools/camtuning.py` | 原厂应用的主摄拍照与 HEIC 落盘已有实测；公开源码包含四摄调色表选择修正。HEVC 编码慢、切换镜头、录像和其他高级拍摄未完成，见[相机进展与性能诊断](docs/camera-mars.md) |
| 网络与电话 | Wi‑Fi、蓝牙、蜂窝基带及上层 Apple 通信服务 | `drivers/wifi/`、`drivers/modem/` 等 | Wi‑Fi 有部分实机记录；蓝牙不完整；蜂窝在隔离 RAM 试验里有原厂通信服务、LTE 注册与 PS 附着证据，但尚未成为稳定可用的日常电话或数据功能，且不属于可刷写的发行镜像 |
| 电源、温度与音频 | 调频与遥测驱动、电池/充电状态、CS35L41 与声音驱动 | `drivers/power/`、`drivers/audio/` 等 | 原厂语音备忘录的真实录音、停止保存、回放及重启取回有上述实机记录；其他媒体、通话上下行、长期稳定性和听感未完成系统验收。能读数和能编译不等于热管理、充电管理或音频通路全面完成；尚无证据支持“发热已解决” |
| 发行资料 | 内核、校验和、使用说明（具体附件以各发行版本为准） | GitHub Releases | 只含可公开再分发的本仓库构建产物；不含 Apple 文件、厂商固件、私钥或设备私有数据 |

这个分层也说明了常见误区：**状态栏里出现运营商名称，甚至能看到蜂窝设置页面，只能证明界面显示了相应文字，不能证明基带已注册、SIM 已鉴权或电话数据面已接通。** 同理，内核中链接了某个驱动、主机上通过模拟测试、真机只看到静态界面，都不应被写成对应功能已经可用。

## 发行附件

过往版本的二进制附件曾包含独立内核、启动镜像和发行说明，不包含 Darwin 用户态或厂商固件。旧版的 `xnu4.img` 是给 ABL `fastboot` 刷入 `boot` 的镜像，内含旧启动链与旧内核；它不是 v0.5 或 v0.6 的附件，不能用它取得本文所述修正。任何刷写前都应备份原厂 `boot`，并按对应发行的 `README-FLASH.md` 核对用途、校验和与回退方法。

**相机调色修正在用户态源码，不在内核附件里。** 要让该修正进入正在运行的 Darwin，需要按仓库的 `userland/` 流程用你自己准备的系统文件重新构建 `root.apfs` / `system.apfs`，不能只替换内核就期待用户态调色逻辑变化。固件、IPSW 与生成的用户态镜像不随 Release 上传。

**v0.5 预览的范围。** 本预览把 Mars 上原厂语音备忘录的录音链路、音频驱动策略和 arm64 I/O 映射空间修正整理为可审查的提交，并补齐变更记录与限制说明。`v0.5-mars-preview` 的 GitHub Release 附独立文件 `hakios-kernel`（SHA‑256 `7d5f1b6fb0c59af82ca374c1c391e141be1a05181f7461bc8dc03cf14d4b44c1`）、使用说明与 `SHA256SUMS`；它是用于已有内核载荷/镜像构建流程的 Mach‑O，**不是可用 `fastboot flash boot` 直接刷入的完整启动镜像，也不是通用安装器**。本次不上传完整启动镜像、根目录 APFS、原厂服务清单或 Darwin 用户态。旧 `v0.4-mars-preview` 及更早版本的附件不代表这组修正，不能把下载旧附件后的表现归因于 v0.5。

**v0.6 预览的范围。** `v0.6-mars-preview` 公开 Mars 蜂窝 bring-up 的阶段性进展与可审查补丁，不把它包装成可用的电话功能。GitHub Release 的 `hakios-kernel`（SHA‑256 `fb35dd7f0ce238e67b1790f85f5ea5f2fbce1c33624002e89d60580f3fa0f23a`）是 Trial 50/51 使用的 Mach‑O arm64 诊断内核，附带 `README-FLASH.md` 与 `SHA256SUMS`。它依赖特定的 RAM 试验根目录、启动参数、自有 Darwin 用户态和匹配固件；这些均不随发行分发，该文件**不是可直接刷入的启动镜像、不是通用安装器，也不能单独启用蜂窝**。仓库新增的六份补丁是阶段成果归档，并非已经自动并入默认构建的完整产品实现；补丁和诊断内核也不能互相替代或声称逐字同源。旧版附件不代表 v0.6 的蜂窝结果。

**v0.7 预览的范围。** `v0.7-mars-preview` 将已验证的音频（`e7073faf`）、Mars 平台（`3a818d80`）、Wi-Fi（`80ea797a`）、相机（`0bf8d8cd`）、`drivers/map` 注册（`9c6930cc`）、文档脱敏（`a894dbde`、`628c7c07`）以及 Trial 52–81 原生蜂窝桥 / IPA v4.9 / `pdp_ip0` 数据面源码（`18dcd8cb`）统一合入主分支，并通过 `tools/drivers-check.py`（95 个文件 / 12 个子系统）。**Trial 81 已在隔离 RAM 环境中通过 `pdp_ip0` 跑通真实 4G LTE 上网（27.6 MB，DNS 解析成功，HTTP/1.1 200 OK，`geod`/`WeatherWidget`/`trustd` 均 `ESTABLISHED`）**；仅在 `46011` 单卡完成端到端实测，其余 3 家运营商仅验证多运营商资源包就绪、未实卡测试。本预览仍为源码整合更新，**不附带可直刷的启动镜像、Apple 文件、固件、SIM 数据或通用安装器**。

**语音备忘录修复分布在哪些层。** 驱动与内核改动在公开源码中；恢复原厂 `com.apple.voicememod.plist` 的 LaunchDaemon 注册，则需要使用者从自己持有的系统文件准备运行根目录。仓库不包含该 Apple 清单、IPSW、打包后的系统镜像或生成的用户态，也不把任何内核附件称为能够自行补回缺失服务的完整刷机包。公开源码虽已整理，但尚未据此交付可复用的完整安装器；实机结论、测试残留和回退边界见[语音备忘录修复记录](docs/voicememos-mars.md)。

**相机基础拍照与性能诊断。** 在已有驱动、调色修正和原厂 Camera / Photos 的基础上，RAM 试运行复测了主摄自动取景、拍照与 HEIC 保存，并把真实成片导出后完整解码。原厂像素渲染阶段约需 0.5–1.0 秒，随后的软件 HEVC 编码通常仍需约 10–15 秒；增加线程数或更换试验质量档没有带来稳定提速，均未采用。只读调用栈诊断进一步确认：编码器确实在多个工作线程上执行，而此前怀疑的 `rootQueue.58` 热栈属于 CMCapture 的缓冲/等待路径。当前没有可发布的编码提速补丁；上述试验仅在临时 RAM 环境运行并已恢复 Android，本更新只公开进展和证据，不发布新的系统镜像、内核附件或 Apple 派生文件。测试条件、数据及未决问题见[相机进展与性能诊断](docs/camera-mars.md)。

## 源码构建的当前状态

仓库为 Linux 构建环境提供脚本并公开了驱动与用户态源码。`v0.7-mars-preview` 已修复 `drivers/map` 注册并通过 `tools/drivers-check.py`（95 files / 12 subsystems），但全新隔离树中直接重建仍缺少部分生成头及用户自备的 IPSW/固件输入；下列命令是开发入口，不是本预览已经验证通过的通用复现步骤。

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

- **不是完整原生手机系统**：关键的电话、短彩信、VoLTE、蓝牙音频、相机录像和稳定网络等仍有实质缺口。
- **蜂窝数据已打通，但日常电话仍未完成**：v0.7 在隔离 RAM 试验（Trial 81）中已验证 `pdp_ip0` 跑通 27.6 MB 真实 4G LTE 流量（DNS + HTTP/1.1 200 OK + Apple 后台服务 `ESTABLISHED`）；但仅在电信 `46011` 单卡实测，其余 3 家国内运营商仅保持多运营商 bundle 就绪、未实卡测试。`CommCenter` 自身接管自动拨号、稳定信号格显示、VoLTE/IMS、语音通话、短信、eSIM 及长时稳定性仍待完成；仓库不分发 Mav17 固件、Apple 服务清单、SIM 配置或可直刷镜像。
- **不是通用刷机包或安装器**：发行镜像由 `fastboot` 在 ABL 下显式刷写，不能由 HakiOS loader 的 fastboot 命令代刷；在 RAM 中运行开发者载荷与已刷写的 `boot` 是两种状态。
- **发热与卡顿未解决**：CPU 能切频、TSENS 能读数，不代表已有成熟的调度和热管理；不能据单个降频原型承诺日常体验。
- **相机仍未完整**：主摄经原厂应用拍照并保存真实 HEIC 的链路已跑通，但软件编码仍是明显瓶颈。色彩主观表现、白平衡、各镜头一致性、超广与长焦虚拟多摄、夜景、人像深度、防抖、录像及慢动作仍需逐项实测；不能把基础成片成功等同于完整相机或编码速度已修复。
- **文档与代码可能不一致**：上游保留了较长的英文历史文档；本仓库入口与发行说明仅维护中文。遇到冲突时，以当前源码、发行附件的校验和与实机日志为准。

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
