<p align="center">
  <a href="https://github.com/coldreset/hackios-mars">
    <img src="docs/assets/banner.svg" alt="HakiOS Mars · Xiaomi 11 Pro (mars)" width="100%">
  </a>
</p>

<p align="center">
  <a href="https://github.com/coldreset/hackios-mars/stargazers"><img alt="Stars" src="https://img.shields.io/github/stars/coldreset/hackios-mars?style=flat-square&label=Stars"></a>
  <a href="https://github.com/coldreset/hackios-mars/network/members"><img alt="Forks" src="https://img.shields.io/github/forks/coldreset/hackios-mars?style=flat-square&label=Forks"></a>
  <a href="https://github.com/coldreset/hackios-mars/issues"><img alt="Issues" src="https://img.shields.io/github/issues/coldreset/hackios-mars?style=flat-square&label=Issues"></a>
  <a href="LICENSE"><img alt="License" src="https://img.shields.io/github/license/coldreset/hackios-mars?style=flat-square&label=License"></a>
  <img alt="Platform" src="https://img.shields.io/badge/platform-XNU%20%2B%20iOS%2016.5-blue?style=flat-square">
  <img alt="Device" src="https://img.shields.io/badge/device-Xiaomi%2011%20Pro%20(mars)-orange?style=flat-square">
  <img alt="Boot" src="https://img.shields.io/badge/boot-RAM%20only-green?style=flat-square">
</p>

<h1 align="center">HakiOS Mars · 小米 11 Pro (mars)</h1>

<p align="center">
  让 2021 年的小米旗舰，跑起 <b>XNU</b> 与 <b>iOS 16.5 用户态</b><br>
  RAM 启动 · 不刷分区 · 研究向移植项目<br>
  由 <a href="https://github.com/coldreset">coldreset</a> 维护 · 上游 <a href="https://github.com/oosexgang/hakios-xnu-kernel">HakiOS</a>
</p>

<p align="center">
  <a href="README.en.md">English</a> · <b>简体中文</b> · <a href="README.uk.md">Українська</a>
</p>

> **重要声明**
>
> 本项目是独立的开源研究项目，与 Apple、小米、高通均无关联。仓库不包含、也不分发 Apple 的 iOS/Darwin 系统文件、IPSW、App Store 内容、厂商固件、密钥或任何账号凭据。完整系统需要你使用自己合法持有的设备与固件自行准备；是否可以使用、如何合规使用，由你自行判断并承担全部责任。禁止将本项目用于商业用途、绕过 DRM、设备破解或其他违法用途。
>
> 默认全部在内存中运行，不写入手机分区；退出后手机回到原有 Android。请只在你自己拥有的设备上测试。

## 目录

- [项目简介](#项目简介)
- [本项目与上游](#本项目与上游)
- [当前进度](#当前进度)
- [硬件平台](#硬件平台)
- [系统架构](#系统架构)
- [快速开始](#快速开始)
- [构建与启动](#构建与启动)
- [项目结构](#项目结构)
- [已知问题与路线图](#已知问题与路线图)
- [参与贡献](#参与贡献)
- [法律与许可](#法律与许可)
- [致谢](#致谢)
- [交流与反馈](#交流与反馈)

## 项目简介

HakiOS 把 Apple 开源的 **XNU 内核**（xnu-8796.121.2）适配到高通 SoC 的 Android 手机，目标是在不改动 Android 分区的前提下，让手机以 RAM Boot 方式启动 XNU，并在其上运行 **iOS 16.5 / Darwin 用户态**，获得接近 iPhone 的界面与交互。

本项目是 HakiOS 的 **Xiaomi 11 Pro（mars / SM8350）** 移植仓库，基于上游 [oosexgang/hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel)，维护者为 [coldreset](https://github.com/coldreset)。它包含 mars 的设备配置、驱动适配、运行脚本与实机验证记录。

**它不是**：不是刷机包，不是越狱工具，不是 iOS 模拟器，也不提供任何 Apple 版权文件。它是一张“研究用的试验台”。

## 本项目与上游

- **上游 [HakiOS](https://github.com/oosexgang/hakios-xnu-kernel)**：XNU 内核移植、通用驱动、加载器与工具链。
- **本项目（HakiOS Mars）**：小米 11 Pro（mars / SM8350）的设备层、驱动适配、实机 bring-up、验证记录与运行脚本，由 [coldreset](https://github.com/coldreset) 维护。
- 本仓库保留上游的许可证与署名；对上游代码的修改以 patch / 新增文件的形式记录在 `xnu/`、`drivers/` 中。

## 当前进度

> 状态以实机日志为准；详细说明见 [docs/devices/mars.md](docs/devices/mars.md)。

| 模块 | 状态 | 说明 |
|---|---|---|
| 启动链 / 显示 | 已实机验证 | UEFI/xl 进入内存，1440×3200 点亮；常驻根镜像移到 4 GB 以上，低 8 MB 留给 Wi-Fi 的 MHI ring |
| 触摸 | 已实机验证 | ST FingerTip FTM5（SPI）；点按、拖动可用，Home/多任务手势仍有粗糙处 |
| CPU | 已实机验证 | 8 核全部上线，A78/X1 可到最高 OPP（`cpufreq=1`） |
| GPU | 已实机验证 | Adreno 660，21 步 bring-up；Mesa freedreno OpenGL ES |
| 电池 | 已实机验证 | ADSP battmgr：容量、电压、电流、温度、充电状态；PMIC 侧同时记录充电状态 |
| 温度 | 驱动已开，本机未验证 | 热区改由设备树读取，换板只改 dts；`CONFIG_HAKIOS_THERMAL=y`，尚无 mars 上的实机读数 |
| Wi-Fi | 已实机验证 | QCA6490 PCIe：关联、DHCP、DNS、TCP 均已验证；station 面拆出供 AHB/PCIe 共用；固件异常会留下 RDDM/QDSS 转储；长稳未测 |
| 蜂窝数据 | 部分可用 | 移动数据端到端验证；VoLTE 仍被 IMS 挡下——MCFG 选择已排除（`hVoLTE_OPNMKT_CT` 与 Android 对同一张卡的选择一致），剩下注册时序 |
| 蓝牙 | 部分可用 | UART、冷启动 HCI 身份、固件下载、复位与地址回读已验证；无完整 host 栈与界面 |
| 音频 | 仅编译通过 | CS35L41（双 I2C 功放）、sound_mars 与 Q6VOICE 已完成；WSA 未启用，尚未在设备上运行 |
| 按键 | 部分可用 | 电源/音量键可读，音量上键可达 backboardd；无音量条（无音频设备） |
| 存储 | 部分可用 | 系统镜像常驻内存；UFS 写入未启用 |
| App Store / Sileo | 已内置 / 未完整验证 | 两者在镜像中；App Store 下载的 App 受 FairPlay 保护，无法运行，侧载未加密 IPA 可行 |
| 相机 | 已实机验证（部分功能） | 四摄（S5KGN2 宽、S5K3T2 前、OV13B10 超广、OV08A10 长焦）按本机 dtbo 打通：`cam=4` 真帧、`cam=5` 的 `/dev/hakios-camera` 经 `libhakios.media` 注入 mediaserverd；Camera.app 实时预览、HEIC 拍照（后 4032×3024 / 前 3088×2320）、写入相册、点按对焦已验证；校色调优、0.5x/2x 多摄与夜景/人像/录像未完成 |
| 振动 | 驱动在树，本机未启用 | Awinic AW86927 线性马达（`hakios.haptic.c`，1005 行），波形来自 `fw-haptic/`，该目录未随仓库提供 |
| 传感器 / GPS / NFC | 未开始 | 无对应驱动 |
| USB 主机 | 待验证 | 全功能镜像测试项包含 `idevice_id` / `ideviceinfo` |

## 硬件平台

| 项目 | 规格 |
|---|---|
| 设备 | Xiaomi 11 Pro（`mars`） |
| SoC | Qualcomm SM8350 “lahaina” / Snapdragon 888 |
| 内存 | 12 GB |
| 屏幕 | 1440×3200 AMOLED，120 Hz |
| GPU | Adreno 660 |
| Wi-Fi | QCA6490（PCIe） |
| 音频 | CS35L41 双 I2C 功放 + TERT_MI2S |
| 存储 | UFS 3.1（本项目默认只读/RAM） |

## 系统架构

```mermaid
graph TD
    A[U-Boot / xl RAM Loader] --> B[XNU 8796.121.2]
    B --> C[Darwin / iOS 16.5 用户态<br/>由你自行准备]
    B --> D[HakiOS 驱动层]
    D --> E[显示 / 触摸 / GPU / CPU]
    D --> F[Wi-Fi / 蓝牙 / 基带]
    D --> G[音频 / 电池 / 温度]
    C --> H[SpringBoard / 设置 / Sileo / App Store]
```

> 图中“iOS 16.5 用户态”不在本仓库中；你需要使用自己合法持有的 IPSW，在本机解包生成系统镜像。仓库只提供内核、驱动、加载器和工具。

运行方式：

- 默认 `fastboot boot` / `xl` 进入内存，系统在 RAM 中运行；
- 不刷写分区；长按电源键退出并回到 Android；
- 仅在显式开启 `ufs_write=1` 且你自行创建 `darwin` 分区时才会写入。

## 快速开始

> 以下命令以小米 11 Pro（mars）为例；完整步骤与参数见 [docs/devices/mars.md](docs/devices/mars.md) 和 [docs/getting-started/](docs/getting-started/index.md)。

### 环境

- Linux（Ubuntu 22.04+ 推荐）
- `adb`、`fastboot`
- Python 3、clang/lld、make
- 一台已解锁 Bootloader 的小米 11 Pro（mars）
- 你自己的 iOS 16.5 IPSW 与手机固件（仓库不提供）

### 获取源码

```sh
git clone https://github.com/coldreset/hackios-mars.git
cd hackios-mars
```

### 构建

```sh
python3 tools/hakios-config.py defconfig mars mini touch perf power
make kernel
SYSTEM=1 GL=1 BTNATIVE=1 BTCOMPAT=1 BTBOOTSTRAP=1 make images
```

> 具体开关以你的设备配置为准；`SYSTEM=1` 会生成常驻系统镜像。构建脚本会检查你本机的 IPSW/固件路径。

## 构建与启动

```sh
export DEVICE=mars
adb reboot bootloader
./devices/mars/run.sh 1800
```

> `run.sh` 会先检查镜像与开关；缺少任何一项会拒绝启动。测试结束后长按电源键约 15 秒返回 Android，然后确认：

```sh
adb shell getprop sys.boot_completed   # 应为 1
```

## 项目结构

| 目录 | 内容 |
|---|---|
| `drivers/` | mars 及通用驱动：显示、触摸、GPU、Wi-Fi、蓝牙、音频、电源、温度、基带 |
| `xnu/` | 对 Apple 开源 XNU 的补丁与新增文件（APSL 2.0） |
| `xnuloader/` | UEFI 加载器 |
| `userland/` | 用户态程序、库、镜像构建、launchd 任务 |
| `devices/mars/` | mars 的设备配置、U-Boot、设备树、运行脚本 |
| `docs/` | 架构、移植、驱动、法律与设备文档 |
| `prebuilt/` | 由本仓库源码构建的内核/加载器/用户态（不含 Apple 数据） |
| `tools/` | APFS、固件、配置、测试工具 |
| `wifi/lx/` | Linux 兼容层与 ath11k 适配 |

## 已知问题与路线图

- **蜂窝 / IMS**：数据已通，VoLTE 卡在 IMS。MCFG 已排除——PDC 选中的 `hVoLTE_OPNMKT_CT` 与 Android 对同一张 CT 卡报的 `NV#71546=7` 一致；IPv4 回 `208 PDN_IPV4_CALL_DISALLOWED`，IPv6 回 `9/1 prefix unavailable`，说明请求本身没问题。剩下唯一假设是时序：Android 在 NR SA 完全注册、operator 非空后才发 IMS Start，这里发得早。下一步给隔离 IMS PDN 加注册闸门（`modem_ims_gate_ms`），判据是 `pcscf` 变非空。完整记录见 [docs/cellular-mars.md](docs/cellular-mars.md)。
- **音频**：CS35L41 与 sound_mars 已编进内核，但从未在设备上跑过；下一步实机看 `cs35l41: Enable(1)` 是否超时，`-110` 按 IRQ1 轮询的已知问题处理。
- **相机**：四摄驱动已在实机跑通（`cam=4` 真帧、`cam=5` 的 Darwin 帧流）；Camera.app 预览、HEIC 拍照（后 4032×3024 / 前 3088×2320）、写相册已验证。剩余：色彩/镜头校调（`load_tuning` 的旧传感器名表与 `camtuning.py` 选到的恒等 CCM 模块）、0.5x/2x 多摄虚拟设备、夜景/人像/录像。完整记录见 [docs/camera-bringup.md](docs/camera-bringup.md)。
- **蓝牙**：对端发起配对可用；iOS 发起配对需要 pairing agent / IO capability，待补。
- **Wi-Fi**：长稳未测；`readme-zh` 与 `wifi-pcie` 两条旧分支的内容已并入 main。
- **App Store**：受 FairPlay 限制，不是移植进度问题——模拟的 SEP 拿不到解密密钥；侧载未加密 IPA 可行。
- **振动 / 传感器 / GPS / NFC**：振动驱动在树但缺波形文件，其余无驱动。
- **链接密钥持久化**：推迟到双系统持久化阶段。

## 参与贡献

欢迎提交 Issue / PR。请遵守：

1. 只提交你自己有权发布的代码与文档；
2. 不提交 Apple 系统文件、厂商固件、密钥、Wi-Fi 密码、蓝牙地址或任何账号凭据；
3. 一次 PR 只做一件事，并在描述中写清实机验证结果；
4. 不破坏 RAM Boot / 不刷分区的默认行为；
5. 新增驱动请附上来源与许可证说明。

## 法律与许可

- **XNU 修改**（`xnu/hakios.patch`、`xnu/files/`、`drivers/`）：Apple Public Source License 2.0，见 [LICENSE.APSL](LICENSE.APSL) 与 [COMPLIANCE.md](COMPLIANCE.md)。
- **本项目原创代码**（`xnuloader/`、`userland/src/`、`tools/`、`docs/`、`devices/` 等）：MIT，见 [LICENSE](LICENSE)。
- **第三方组件**：见 [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md) 与 [NOTICE](NOTICE)。
- **不分发**：Apple 的 Darwin/iOS 文件、IPSW、App Store 内容、厂商固件、密钥、证书、激活数据。详细说明见 [LEGAL.md](LEGAL.md)。

> 本项目与 Apple Inc. 无任何关联；Apple、iPhone、Darwin、XNU 等商标归其各自所有者。若你认为仓库中的某个文件侵犯了你的权利，请开 Issue，我们会处理。

## 致谢

- [Apple XNU](https://github.com/apple-oss-distributions/xnu)（APSL 2.0）
- [U-Boot](https://www.denx.de/wiki/U-Boot)（GPL-2.0+）
- [Linux ath11k](https://wireless.wiki.kernel.org/en/users/drivers/ath11k)（GPL/BSD）
- [Mesa / freedreno](https://www.mesa3d.org/)（MIT 等）
- [Procursus / Sileo](https://procursus.social/)（各自许可证）
- 上游 [oosexgang/hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel) 与所有贡献者

## 交流与反馈

- Bug / 功能建议：[Issues](https://github.com/coldreset/hackios-mars/issues)
- 讨论：[Discussions](https://github.com/coldreset/hackios-mars/discussions)
- QQ / 微信群：待补充（可在 Issue 中提议）

## Star 历史

[![Star History Chart](https://api.star-history.com/svg?repos=coldreset/hackios-mars&type=Date)](https://star-history.com/#coldreset/hackios-mars&Date)

## 贡献者

<a href="https://github.com/coldreset/hackios-mars/graphs/contributors">
  <img src="https://contrib.rocks/image?repo=coldreset/hackios-mars" />
</a>

---

<p align="center">如果这个项目对你有帮助，欢迎 Star / Fork / 提交 Issue。</p>
