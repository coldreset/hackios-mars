# HakiOS Mars · v0.6-mars-preview 使用与校验说明

适用设备：小米 11 Pro（代号 `mars`，SM8350）。对应源码与文档：[`v0.6-mars-preview`](https://github.com/coldreset/hackios-mars/tree/v0.6-mars-preview)。

> **这是蜂窝 bring-up 的阶段研究附件，不是可直接刷入的内核或完整安装包。** 本发行只附一次隔离 RAM 试验使用的诊断内核 `hakios-kernel`、本说明和 `SHA256SUMS`。它不包含原厂 Darwin 用户态、运行根目录、Mav17 preboot、固件或 SIM 配置，也不保证可在另一台设备、另一个镜像或全新构建中直接启动。

## 附件

| 文件 | 内容 |
| --- | --- |
| `hakios-kernel` | 在 Trial 50/51 隔离 RAM 蜂窝试验中使用的 Mach-O arm64 诊断内核，供已有兼容试验流程的研究者检查或复验 |
| `README-FLASH.md` | 本说明：范围、校验、依赖与恢复边界 |
| `SHA256SUMS` | 上述两个文件的 SHA-256 |

GitHub 自动生成的 *Source code (zip)* 与 *Source code (tar.gz)* 是标签对应的源码归档，不是刷机附件。仓库中的六份 Trial 50 补丁是供审查的归档，不是自动构建脚本，也不能从它们逐字重建本附件。旧版 `hakios-kernel` 或旧缓存中的完整磁盘镜像不代表 v0.6 的蜂窝结果。

## 校验

`hakios-kernel`：16,525,648 字节。SHA-256：

```text
fb35dd7f0ce238e67b1790f85f5ea5f2fbce1c33624002e89d60580f3fa0f23a
```

PowerShell：

```powershell
Get-FileHash .\hakios-kernel -Algorithm SHA256
Get-FileHash .\README-FLASH.md -Algorithm SHA256
```

Linux 可在附件所在目录运行 `sha256sum -c SHA256SUMS`。哈希或大小不符时不要使用。

## 记录了什么

- 这是带蜂窝 bring-up 诊断输出的研究内核，不是为日常使用精简过的发行内核。在对应的 RAM 试验中，内核加载原生 QBB 桥并让原厂 `CommCenter` 与基带通信；Trial 50/51 的日志中观察到 DMS `ONLINE`，以及 NAS `REGISTERED`、`PS_ATTACHED`、3GPP 和 LTE。
- 观察窗口约 120 秒。电话在试验结束后回到 Android；这证明的是该受控环境里的阶段性蜂窝进展，不是长时间稳定连接或日常电话功能验收。
- 没有验证通过蜂窝 PDP 上下文进行 IP/DNS/互联网访问、运营商名称与信号格的稳定呈现、eSIM、短信、语音通话、VoLTE 或语音音频。仅出现 LTE 注册与 PS 附着不等于这些功能已经可用。
- 这是隔离 RAM 试验结果，不是默认主线构建、原厂 Android 修改、可持久刷写的蜂窝固件或已发布的默认安装流程。完整证据索引和六份可审查补丁见仓库 [`patches/cellular-trial50/README.md`](https://github.com/coldreset/hackios-mars/blob/v0.6-mars-preview/patches/cellular-trial50/README.md)。

## 使用边界

1. **不要执行 `fastboot flash boot hakios-kernel`。** 它是裸 Mach-O arm64 内核，不是 `boot.img` 或 UEFI 载荷；它不会把普通 Android 或任意已有 Hakios 系统变成可打电话的系统。
2. 该二进制是在特定内核构建目录、启动参数和实验根文件系统下验收的。它依赖未随发行提供的 Darwin 用户态、APFS 根、Mav17 原厂数据、基带固件、`CommCenter` 服务配置及 RAM 启动流程。没有这些输入时，仅替换一个内核文件不能预期得到本文记录的结果。
3. 公开补丁说明了 QRTR/QMI 容量与服务扩展、`/fw/` 到 `/redwood/fw/` 的固件回退及实验用 Mav17 preboot bind 挂载等内容；它们是阶段变更摘录，不等于完整产品实现。仓库不分发任何 Apple 二进制、原厂属性清单、IPSW、厂商固件、用户配置或设备标识。
4. **只在自己有可信备份的设备上试验。** 本附件本身不修改手机，也不包含自动安装、持久刷写或通用恢复工具。任何研究者自行组装的 RAM 启动或测试候选都应先可行恢复到已知良好的系统；不要把本说明的 RAM 试验结果理解为已经提供了恢复镜像。

## 恢复边界

本发行不包含 `recovery.img`、`boot.img`、root APFS、系统镜像或擦除/重刷脚本。若你的独立开发流程因自行测试而需要退出非日常系统，应按你自己已备份并核对过的启动链路恢复，不要用本诊断内核充当恢复件。RAM 试验的“已回 Android”是原实验记录中的设备状态，不是对所有使用方式的保证。

项目与反馈：<https://github.com/coldreset/hackios-mars>
