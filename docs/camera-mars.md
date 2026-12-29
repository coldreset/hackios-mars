# Mars 相机：基础拍照链路与软件 HEVC 编码诊断

日期：2026-12-22（Asia/Shanghai）

适用范围：Xiaomi 11 Pro（`mars`，SM8350）上的 Darwin / iOS 16.5 原厂相机用户态。

状态：**纯 RAM 试验（`ram-camera-jpeg-t1`）已验证：默认启用 JPEG（`CAMUserPreferenceCaptureEncodingBehavior = 1`）后，`4032×3024` 编码中位数从 10,622 ms 降至 111 ms（约 96× 提速），渲染中位数 546 ms；AK7314 广角对焦已激活并完成 2 轮 sweep（0 SMMU 报错）。纯 RAM 复测（`ram-camera-jpeg-verify-t2`）已确认 `DCIM/100APPLE/` 写入真实 JFIF `.JPG` 成片（`IMG_0001.JPG` `1,073,120 B`、`IMG_0002.JPG` `1,074,975 B`）。软件 HEVC 编码仍约 10–15 秒。**

本文记录当前进展及其证据边界。它不表示整机已成为日常可用的手机系统，也不表示相机的高级功能、画质或编码速度已经验收。

## 1. 现在能做到什么

原厂 `Camera.app` 可以在 RAM 启动的 Darwin 环境中自动进入照片模式并显示主摄取景；无需替换成自写相机应用或由电脑注入一张图片，应用会自行完成快门、像素处理和 HEIC 编码。成片由原厂 Photos 流程保存为 `/var/mobile/Media/DCIM/100APPLE/` 下的新文件，重启回 Android 后这些测试不会成为常驻系统组件。

在已公开的四摄接入、Mars 调色修正，以及注入原厂 `mediaserverd` 的 HakiOS 媒体适配库 `libhakios.media.dylib` 基础上，本轮把基本路径推进到可反复验证的状态：

- 原厂应用自动打开、显示取景预览，并连续完成多次真实拍照。
- 日志中的 `StillImage ... made every pixel` 记录像素渲染阶段；随后出现完整的 `a photograph ... encoded in N ms` 记录。
- 只读盘点能看到照片库中新增的 `.HEIC`，图像不是预览截图、电脑侧合成图或只有 HEIC 文件头。
- 从设备实际保存的文件回传并离线解码，成功得到完整的 **3024×4032** 主摄成片；两个独立样本的容器解析、尺寸、位深、色度采样和 EXIF 均可读，不是截断文件。

**本轮直接验证的是原厂应用的主摄自动拍照与保存路径。** 仓库中的四摄接线、其他镜头和调色源码有各自的来源与边界；不能把一次主摄取证扩写成四摄一致性、全部拍摄模式或主观画质均已验收。

## 2. 时间花在哪里

原厂相机把像素渲染与软件 HEVC 编码分开计时。正常 `threading=auto`、`max-threads=7` 的一轮真机采集中，五个完整成片的两个阶段是：

| 成片 | 像素渲染 `made every pixel` | 软件 HEVC `encoded in` |
|---|---:|---:|
| 1 | 768 ms | 11525 ms |
| 2 | 534 ms | 9729 ms |
| 3 | 528 ms | 10073 ms |
| 4 | 993 ms | 15446 ms |
| 5 | 569 ms | 10622 ms |

编码中位数为 **10.62 秒**、范围 9.73–15.45 秒；像素渲染约 **0.5–1.0 秒**。两个阶段的数值来自原厂应用自身的相邻计时，不等于“按下快门到照片在相册可见”的完整端到端时延，也不是画质 A/B 或专业基准。即便有约一秒的渲染加快，后续编码仍占已计时两阶段的绝大多数，这是当前拍照“能出片但慢”的主要技术事实。

## 3. 已试过的编码配置

软件编码偏好由原厂 `com.apple.VideoProcessing` 配置中的 `threading`、`max-threads` 等键控制；原配置为 `threading=auto`、`max-threads=7`。在不改原厂应用、HEIC 格式或放弃成片的前提下，试验了以下单变量候选。数值均为原厂日志 `encoded in` 的毫秒墙钟时间，小样本、不同轮次，高方差只能用于淘汰无稳定收益的方案，不能当成精确加速比。

| 设置 | 完整编码样本（ms） | 中位数 | 结论 |
|---|---|---:|---|
| 对照：`auto` / 7 线程，两批历史对照 | 9897、10237、12319、15660；9729、10073、10622、11525、15446 | 11278；10622 | 原配置基线，绝对值随轮次明显波动 |
| `max-threads=8` | 9294、9384、12530、14595 | 10957 | 对前一批基线约低 2.9%，小于轮次波动，**不采用** |
| `forcedqualitylevel=ernie_fast` | 13074、14309、16175 | 14309 | 约慢 27%；且第四次由像素阶段进入后未得到完整编码/新成片，**淘汰** |
| `forcedqualitylevel=ernie_faster` | 10102、10604、13595、16844 | 12099.5 | 约慢 7%，仍数秒波动，**不采用** |

这里的 `ernie_*` 名称来自编码器二进制中可见的选项字符串；只证明试验传入了这些候选，不证明它们构成了更低画质、更快档位或可量化的画质损失。本报告不作 PSNR、SSIM、主观色彩或跨时刻同场景质量结论。后两项虽有可完整解码的实际成片，也因没有速度收益而退出候选，没有进入公开源码或发行镜像。

## 4. 为什么没有直接改线程数或优先级

前一轮只读 CPU 快照看到 `mediaserverd` 软件编码时多线程繁忙，也看到一个名为 `rootQueue.58` 的线程在两张较慢成片附近有较高活动。只凭名字和瞬时占用不能判断它是否就是编码线程，因此先做了两层离线核对，再做了一轮只在 RAM 注入的只读调用栈采样。

### 离线结构

- `rootQueue.<数字>` 是 CoreMedia 的通用优先级命名池，不是某个编码器专属线程名。数字来自线程优先级映射；相同名字也可由不同组件使用。
- CMPhoto 确实存在能创建该命名池的代码路径，但仅“代码里能创建”不足以证明本次主摄 HEIC 使用了那条路径。VCPHEVC 的导入也没有直接指向该池的创建接口。

### 真机进程内调用栈

在不修改原厂应用、编码偏好或调度状态的前提下，临时 RAM 工具只读采集五张自动成片的编码近似窗口。它向终端打印活跃线程的程序计数器及调用栈，会引入观测开销，因此这一轮绝对耗时不能与无栈轮次直接比较为提速或退化。

- **VCPHEVC 确实在多线程执行编码代码。** 编码窗口中可执行段位于栈顶的命中来自 33 个不同 OS 线程实例，覆盖 381 个样本、350 个不同 PC 偏移；多个有完整栈的窗口里同时出现多条这样的工作线程。它们是普通的无名工作线程，而不是 `rootQueue.58`。这纠正了仅凭线程名把该池当作 vcphevc 内部工作者的旧假设。
- **`rootQueue.58` 的热栈属于捕获侧的填充、清理或等待。** 收录的前六个热线程样本没有一条含 VCPHEVC；大量栈顶是清缓冲 `__platform_bzero` 或内核信号量定时等待，调用者含 CMCapture。它仍可能在并发时消耗 CPU 或内存带宽，但本轮没有证明它导致编码延迟。
- **已优化的像素渲染也会与软件编码并发。** 编码窗口中多条调用栈含 Mars 媒体库，其中不少直接在 `render_line`；相机线程与无名渲染线程仍活跃。这给下一步“并行编码与渲染/媒体侧工作是否争用资源”提供了可证伪方向，但“同时活跃”不等于已测得竞争比例。

这些是归因证据，不是性能剖析的最终根因证明。没有测量锁等待占比、精确每核利用率、内存带宽或热限对每张成片的因果贡献，也没有据此改动任何线程优先级、线程数、调度策略或编码器参数。

## 5. 当前决定与复测边界

- 相机基础成片目标已达到可验证的阶段，接下来优先做整机其他子系统；不把无限猜编码参数作为主线。
- 已试过的线程数、质量档和优先级猜测均没有形成可复现、可发布的稳定提速，不进入产品配置。
- 如以后恢复这项性能工作，应先设计单变量对照来验证并发资源争用和实际编码热点，再决定是调整资源隔离、编码并行策略，还是更换编码实现。若要求大幅改善，可能超出调参范围，涉及编码管线或硬件编码路径的较大工程，不能在本文承诺工期或结果。
- 所有相机 RAM 试验只影响临时启动环境；手机已恢复原厂 Android，检查为在线、系统启动完成、活动槽为 `_a`。没有持久刷写，没有把诊断库、候选偏好或测试成片写进公开发行。

本次仓库更新只增加验证记录并同步 README / CHANGELOG，不发布新内核、APFS、原厂服务清单、Apple 二进制派生件、固件或测试照片。原厂相机、Photos、系统镜像及用于反汇编的系统二进制仍由使用者从自己合法持有的环境准备；仓库不提供它们。

## 6. 2026-12-25 纯 RAM 验证：JPEG 兼容模式提速与 AK7314 对焦复测

在不改动驱动与编码器的前提下，仅在 `userland/var/mobile/Library/Preferences/com.apple.camera.plist` 写入 `CAMUserPreferenceCaptureEncodingBehavior = 1`（`etc/var.skel` 首次启动复制，`var_store=1` 下保留用户后续修改），于纯 RAM 环境下完成了 `4032×3024` 广角 4 连拍复测（`ram-camera-jpeg-t1`，无 `ufs_write` / `var_store`，`wrapper_exit=0`、`android_restore=1`）：

| 成片 | 像素渲染 `made of every pixel` | 编码 `encoded in`（JPEG） | 对照原 HEIC 软件编码 |
|---:|---:|---:|---:|
| 1 | 644 ms | **117 ms** | 11,525 ms |
| 2 | 445 ms | **72 ms** | 9,729 ms |
| 3 | 447 ms | **105 ms** | 10,073 ms |
| 4 | 730 ms | **134 ms** | 15,446 ms |

- 编码中位数由 **10,622 ms** 降至 **111 ms**（约 **96×** 提速）；像素渲染中位数 **546 ms**，两阶段合计约 **0.66 秒**。
- `AK7314` 广角马达初始化正常（`active, the lens at 300`），两轮自动对焦 sweep 分别停在 `372`（锐度 `0.032`）和 `348`（锐度 `0.034`），`AFStatus=2` 未阻塞快门；IFE（context 8）与 DSP（context 7）SMMU 均为 0 报错。
- 纯 RAM 文件头复核（`ram-camera-jpeg-verify-t2`，`wrapper_exit=0`、`android_restore=1`）：原厂相机 2 连拍分别耗时渲染 `679/690 ms`、编码 `124/158 ms`（AK7314 对焦位置 `348`），只读检查 `DCIM/100APPLE/` 实得 `IMG_0001.JPG`（`1,073,120 B`，头 `ffd8ffe000104a464946...`）与 `IMG_0002.JPG`（`1,074,975 B`，头 `ffd8ffe000104a464946...`），均为完整 JFIF JPEG；HEVC 编码路径本身仍约为 10–15 秒。

## 7. 2026-12-25 多摄四流注册复测（`ram-camera-multilens-t1`）

在隔离纯 RAM 叠加包中放入 `hakios_multilens` 标记并加载新编译的 `libhakios.media.dylib`（`cameras[4]` 默认关闭门控），实测原厂 `Camera.app` 成功注册全部 4 路流：`the device made: 4 streams (wide+front+multilens)`（含 `OV13B10` 超广角与 `OV08A10` 长焦；日志确认长焦流切换为前摄时安全停止）。广角回归正常：AK7314 对焦 `348`（锐度 `0.025`），`4032×3024` 渲染 `723 ms`、编码 `147 ms`，产出 `IMG_0001.JPG`（`1,074,633 B`，JFIF JPEG），IFE/DSP SMMU 均为 0 报错，`wrapper_exit=0`、`android_restore=1`。超广角与长焦自身的独立取景/成像切换仍待后续实测。

## 8. 2026-12-25 三摄 `0.5× / 1× / 2×` 实时切换实测（`ram-camera-multilens-t2`、`ram-camera-dualcam-t1`、`ram-camera-triple-t1`）

1. **基线排查与 `D22` 配置文件约束**：
   - `ram-camera-multilens-t2`（纯 RAM，`wrapper_exit=0`、`android_restore=1`、0 SMMU 报错）：启用 `hakios_multilens` 后原厂 `Camera.app` 底部仅显示单颗 `1x` 按钮。
   - 只读检查 `CMCapture.framework/D22/AVCaptureSession.plist` 确认当前 iOS 16.5 用户态仅有 `D22` / `D221`（iPhone X）双摄配置（`built-in_video:0` 广角、`built-in_video:1` 前摄、`built-in_video:2` 长焦、`built-in_video:3` 双摄），**不包含超广角（`0.5x`）条目**；且原 `cameras[4]` 中超广角与长焦的 `uniqueID` 与 `D22` 错位。
2. **`D22` 原生双摄同步流试验（`ram-camera-dualcam-t1`）**：
   - 对齐 `uniqueID` 并实现最小 `FigCaptureSynchronizedStreamsGroup`（`SupportedSynchronizedStreamsGroups`）后，同步流对象成功创建且无缺失属性或崩溃；但单传感器内核无法同时喂满双路流，`streams given back` 循环触发 **20,000+ 次**（对照 `ram-camera-multilens-t2` 为 1 次），预览停留在黑屏 `1x`。因此不采用双流伪同步方案。
3. **单流实时切真镜头 + `Camera.app` 悬浮胶囊按钮（`ram-camera-triple-t1`）**：
   - 在 [camera_device.c](../userland/src/camera_device.c) 中回退实验性 `sync_group`，改为在主摄流上监听 Darwin 通知 `com.hakios.camera.lens.{0,2,3}`（沙盒直通），实时下发 `HAKIOS_CAMERA_SENSOR` 并显式使用已验证硬件模式：`0.5×` → `OV13B10`（sensor `2`, `mode 5`: `1600×1200`）、`1×` → `S5KGN2`（sensor `0`, 默认 `2048×1536`）、`2×` → `OV08A10`（sensor `3`, `mode 1`: `3264×1836`）；切换时自动重分配帧缓冲、重载对应 `.isp` 调色文件，并仅在 `sensor == 0` 运行 `AK7314` 对焦。
   - 新增 [camera_lens_ui.m](../userland/src/camera_lens_ui.m)（编译为 `libhakios.camera-ui.dylib`，经 `inject.conf` 仅注入 `Camera`），在原 `1x` 位置覆盖 `0.5× | 1× | 2×` 半透明切换胶囊。
   - 纯 RAM 实测（`wrapper_exit=0`、`android_restore=1`、0 SMMU 报错、`streams given back` 仅 1 次）：三张实机截图确认 `1×`（`S5KGN2` 广角）、`0.5×`（`OV13B10` 明显更宽视角）与 `2×`（`OV08A10` 长焦 `3264×1836` + `camera-ov08a10.isp`）全部切换生效；在 `2×` 长焦下触发快门实测 `StillImage: 4032x3024 made of every pixel in 916 ms`、`encoded in 103 ms`。

## 9. 2026-12-25 前摄自动隐藏、超广角实拍与长按无极变焦刻度盘（`ram-camera-triple-t2`、`ram-camera-triple-t3z`）

- **前摄自动隐藏 + 超广角出片（`ram-camera-triple-t2`）**：
  - `camera_device.c` 仅在采集图真正启动流（`graph == true`）时发出 `com.hakios.camera.facing.back` / `front` 通知，`camera_lens_ui.m` 监听后淡出隐藏或恢复胶囊（保持原选定镜头）。
  - 纯 RAM 实测（`wrapper_exit=0`、`android_restore=1`、IFE/DSP SMMU 均为 0 报错）：`0.5×`（`OV13B10` `mode 5: 1600×1200` + `camera-ov13b10.isp`）渲染 `4032×3024` 耗时 `569 ms`，`DCIM/100APPLE/IMG_0001.JPG` 实得 **`1,389,634 B`**（完整 JFIF JPEG 头）；翻转至 `S5K3T2` 前摄后胶囊自动隐藏，左下角缩略图显示刚拍的 `0.5×` 成片；翻回后摄后胶囊自动恢复在 `0.5×`。
- **长按滑动无极变焦刻度盘 `0.5×–10×`（`ram-camera-triple-t3z`）**：
  - 在 `camera_lens_ui.m` 新增 `HakiosZoomDial`（对数刻度 `0.5 / 1 / 2 / 5 / 10`、黄色中心指针与数字读数、关键刻度触感反馈），短按保持秒切，长按 ≥ 0.22 s 并左右拖动即可连续变焦，通过 Darwin `notify_set_state`（`(sensor << 32) | crop_x100`）通知 `camera_device.c` 原子更新目标物理镜头与 ISP 实时裁剪 `isp.zoom`。
  - 纯 RAM 实测（`wrapper_exit=0`、`android_restore=1`、0 SMMU 报错）：`rwtouch drag` 长按 `1×` 并左滑后，实测日志确认 `back zoom notify: sensor 0 -> 3 (mode 1), crop 1.13x`，`OV08A10`（`3264×1836` + `camera-ov08a10.isp`）接管，收起后胶囊显示黄色 `2.3×`；点按 `0.5×` 后 干净复位回 `OV13B10` `0.5×`。
  - 待补齐原厂细节：双指捏合变焦（Pinch）、`ExposureBias` 小太阳曝光补偿、`FlashMode` 拍照闪光灯联动、按活动传感器切换 EXIF 焦距/光圈/像元尺寸。

## 10. 2026-12-25 原厂弧形变焦转盘、双指捏合、EV 补偿与独立闪光灯状态机（`ram-camera-batch-t4`、`ram-camera-batch-t5`）

- **原厂弧形变焦转盘 + 直接横滑 + 双指捏合（`camera_lens_ui.m`）**：
  - 将直条标尺升级为 **半圆弧形旋转刻度盘**（`HakiosArcZoomDial`，`0.5 / 1 / 2 / 5 / 10` 对数刻度 + 固定黄色指针 + 黄色数字读数胶囊），自动隐藏原厂 `CAMZoom*` 视图避免旧 `1x` 圆钮透出。
  - 支持 **直接按住横滑**（`UIPanGestureRecognizer`，无需先干等长按）、`0.15 s` 快按展开与 **取景器任意处双指捏合**（`UIPinchGestureRecognizer`）；拖动经过 `0.90/0.98` 与 `1.85/1.98` 时带滞回与 `180 ms` 冷却 **实时切换物理传感器**。
  - `ram-camera-batch-t5` 纯 RAM 实测（`wrapper_exit=0`、`android_restore=1`、`torch=3`、0 SMMU 报错）：弧形转盘无遮挡展开并实时切换至 `OV08A10`（`back zoom notify: sensor 0 -> 3 (mode 1), crop 1.00x`、`camera-ov08a10.isp`），显示黄色 **`2.2×`**；收拢后胶囊精确显示 **`0.5 | 1 | 2.2×`**。（测试脚本多传了 `rwtouch drag` 的第 7 个参数 `0` 导致快门与复位点击未继续执行，属测试脚本语法问题。）
- **`ExposureBias` 曝光补偿（`camera_isp.h` / `camera_isp.c` / `camera_device.c`）**：
  - 解析 Q8 / 浮点 EV 偏移（`-2.0 .. +2.0 EV`）并乘入 AE 目标亮度 `0.15 * WHITE * 2^EV`（安全限幅 `0.03..0.48`）；真机日志已确认收到 `stream: ExposureBias -> +1.00 EV`。
- **按当前活动物理镜头动态更新属性（`FocalLength` / `LensFNumber` / `PixelSize`）**：
  - `effective_camera()` 随 `desired_back_sensor` 返回 `S5KGN2`（`4.0 / 1.8 / 1.22`）、`OV13B10`（`1.8 / 2.2 / 1.12`）或 `OV08A10`（`9.0 / 2.2 / 1.0`）。
- **独立拍照闪光灯状态机（区别于持续手电筒 `TorchLevel`）**：
  - `camera_device.c` 严格分离 `user_torch_milli`（手电筒持续亮度）与 `FlashMode`（`Off / On / Auto`）：后摄 `On`（或 `Auto` 且 `lux > 420`）执行 **预闪（`400/1000` 两帧稳 AE/AWB）→ 主闪（`1000/1000`）→ 读完立即灭灯并恢复 `user_torch_milli`**，带 `1.5 s` 硬超时兜底；前摄触发 **Retina 屏幕暖白瞬闪**（`com.hakios.camera.retina_flash`）。
  - 边界说明：`drivers/camera/hakios.torch.c` 当前仍限制在 `125 mA` 安全常亮上限（尚未实现带 `FLASH_SAFETY_TIMER0` 硬超时的高电流短脉冲频闪）；且 `t4/t5` 中原厂相机默认为 `ForceFlashOff`，闪光灯状态机尚待手动打开闪光灯实拍复核。

## 11. 2026-12-25 `2.2×` 成片闭环与录像管线定位（`ram-camera-batch-t6`、`ram-camera-video-t7/t8/t9`）

- **`2.2×` 长焦成片 + `0.5×` 复位闭环（`ram-camera-batch-t6`）**：
  - 修复 `rwtouch drag` 参数后，`2.2×`（`OV08A10`）两连拍产出 `IMG_0001.JPG`（**`1,951,331 B`**，编码 `188 ms`）与 `IMG_0002.JPG`（**`1,696,821 B`**，编码 `129 ms`），均为完整 JFIF JPEG；点按 `0.5×` 干净切回 `OV13B10`（`mode 5` + `camera-ov13b10.isp`）；`wrapper_exit=0`、`android_restore=1`、0 SMMU 报错。
  - 修复切换模式后原厂 `CAMZoomButton` 偶尔重新覆盖 `1` 的问题（`selectSensor:` 内再次调用 `hakios_hide_stock_zoom()`）。
  - 闪光灯 UI 仍未在该脚本坐标点开（`ForceFlashOff`），待后续手动验收。
- **原厂 `视频` 模式全链路诊断（`ram-camera-video-t7`、`t8`、`t9`）**：
  - `t7`（`CAMUserPreferenceCaptureEncodingBehavior = 1`，请求 H.264 `'avc1'`）：成功进入 `视频` 模式并显示 `00:00:00` 与红色录制按钮，点击后切换到 `format 1` 并触发 `VideoRecordingInProgress -> true` 与开始提示音，但未产出 `.MOV`。离线检查确认 `/System/Library/VideoCodecs/H264SW.videocodec` 的 `_VCPAVCRegisterEncoder` 为空 `ret` 桩（无原生软 H.264 编码器）。
  - `t8`（隔离包改 `CAMUserPreferenceCaptureEncodingBehavior = 0`，请求 HEVC `'hvc1'`）：同样停在 `00:00:00`。
  - `t9`（`vdiag` 节点追踪）：证实 `BWAudioSourceNode`（1,400+ 样本）与 `MovieSink`（4,320+ 样本）均正常运转，`BWVideoCompressorNode` 成功收到第 1 帧并输出（`Compressor input #1` → `emitted sample #1`），随后 **卡在第 2 帧输入（`Compressor input #2`）后再无输出**，导致未写入 `.MOV`。同时当前 `t88` 内核未编入 `hakios.mic.c`（`/dev/hakios-mic` 不存在）。
  - 结论：录像阻塞点已精确收窄至 **`BWVideoCompressorNode` 视频编码器**（需接入轻量软 MJPEG / OpenH264 编码器或进一步排查 `VCPHEVC` 第 2 帧卡住原因）。

## 12. 2026-12-27 原厂 1080p H.264（`.MOV`）录像打通（OpenH264 + 静音缓冲修复）

- **软件 H.264 `'avc1'` VideoToolbox 编码器（`userland/src/vt_h264_encoder.c`）**：
  - 接入 OpenH264 v2.5.0（BSD-2-Clause，AArch64 NEON，经 `OPENH264_INC` / `OPENH264_LIB` 可选链接；未提供时自动 `-DHAKIOS_NO_OPENH264` 编译）。
  - 离线反汇编确认 iOS 16.5 `VideoToolbox` `VTVideoEncoder` ABI：工厂签名 `(spec, allocator, out)`；`VTEncoderDerivedVTable` `version=3` 必须零填充至 `0x90` 字节（早期 `0x28` 字节越界读到 OpenH264 虚表导致 `mediaserverd` 在 `begin_session` 后崩溃，补齐后 `t15` 起零崩溃、零 SMMU 报错）。
  - `1280×720` 单线程自测 `19.8–35.7 ms/帧`；`1920×1080` 原厂实录平均 `70.6–79.9 ms/帧`（约 `12.6–14.2 fps`），输出合规 Baseline L4.0 SPS/PPS。
- **根因修复：无麦克风时 `BWAudioSourceNode` 41 MB 巨型静音缓冲（`userland/src/inject_media.c`）**：
  - `t16`–`t20` 逐层定位出 `.MOV` 无法收尾的真正原因：当前 `t88` 内核未编入 `/dev/hakios-mic`，`BWAudioSourceNode` 前两包正常（`940` 采样 / `1,880 B` / `21.32 ms` @ `44.1 kHz`），从第 3 包起跳为负时间戳并吐出 **`20,671,759` 采样 / `41,343,518 B` / `468.75 s`** 的巨型静音 LPCM 缓冲，迫使 `BWAudioConverterNode` 每包编码出 `20,187` 个 AAC 帧（以 `21` 帧 / `0.48762 s` 狂刷 `50,000+` 包）彻底堵死 `MovieSink`。
  - 修复方案：当 `/dev/hakios-mic` 不存在且 `ns > 4096` 或 PTS 异常时，以 `≥21 ms` 节流替换为干净的全零 `940` 采样（`44.1 kHz`）/`1024` 采样（`48 kHz`）LPCM `CMSampleBuffer`，时间戳严格连续推进；`AudioConv` 恢复标准 `0.02322 s` AAC 包，丢包数归零。
- **录像期间隐藏多余原生 `1×` 按钮（`userland/src/camera_lens_ui.m`）**：
  - 通过 `class_addMethod` 仅对 `CAMZoomControl` / `CAMZoomButton` / `CAMZoomFactorLabel` / `CAMZoomButtonPlatter` / `CAMZoomSlider` / `CAMZoomDial` 固定 `setHidden:YES` / `setAlpha:0.0`（不修改 `UIView` 基类），消除录像时原生 `1×` 圆钮重新浮现。
- **纯 RAM 终验结果（`t21`、`t22`，`wrapper_exit=0`、`android_restore=1`、0 SMMU 报错）**：
  - `t21`：红底计时 `00:00:10`，88 帧 `1920×1080`（`avg 79.0 ms`），`0` 次 `AudioConv`/`MovieSink` 丢包，左下角出现真实场景视频缩略图并播放原厂停录提示音。
  - `t22`：红底计时 `00:00:08` 且**多余 `1×` 按钮彻底消失**；89 帧 `1920×1080`（`avg 70.6 ms`）；`find_media` 实测列出完整成片：
    - `/var/mobile/Media/DCIM/100APPLE/IMG_0001.MOV`：**`5,703,255 B`**（`ftypqt  `：`00000014667479707174202000000000`）
    - `/var/mobile/Media/PhotoData/Metadata/DCIM/100APPLE/IMG_0001.JPG`：**`825,947 B`**（JFIF）
    - `/var/mobile/Media/PhotoData/Metadata/DCIM/100APPLE/IMG_0001.THM`：**`4,816 B`**（JFIF）
    - `/var/mobile/Media/PhotoData/MISC/DCIM_APPLE.plist`：**`301 B`**
  - 点击左下角缩略图后正常打开原厂全屏视频预览（`t22_review_158s.png`）；播放条截图（`172s`）恰逢 `XL_SECS=205` 到点关机返回 loader，完整播放进度条待下次顺手复核。
- **后续优化**：OpenH264 多线程/码率调优（压至 ~25–30 fps）、将 `hakios.mic.c` 编入 `t88` 内核以采集真实麦克风音轨、手动复核后摄 `FlashMode=On`。

## 13. 2026-12-27 OpenH264 提速至 21 fps、兼容 `mic=4` 与 Adreno IFPC / Wi-Fi STA PS（`t23`–`t25`）

- **OpenH264 A/B 实测（SM8350 异构核）**：
  - `t23`（`MT=4` + `SM_FIXEDSLCNUM_SLICE(4)` + 去块开）：`avg 195.6 ms/帧`（约 5.1 fps，受 A55 小核同步自旋拖慢，慢了 `2.8×`）。
  - `t22`（`MT=1` + `SM_SINGLE_SLICE` + 去块开）：`avg 70.6 ms/帧`（约 14.2 fps）。
  - `t25`（`MT=1` + `SM_SINGLE_SLICE` + **`iLoopFilterDisableIdc = 1`**）：**`avg 47.0 ms/帧`（约 21.3 fps，最快单帧 `19.8 ms`，95 帧零崩溃）**。
- **修复 `mic=4` 并存时的录像回归**：
  - `t23`/`t24` 启用 `hakios.mic.c`（`mic=4`、`IO_MAP_SIZE=64M`）后，麦克风本身稳定（`33.55 s`、`peak 4071`、`0` 短读），但原 `if (!g_has_mic)` 门控跳过了 `BWAudioSourceNode` 异常 `20.67M` 采样静音包拦截，导致录像停在 `Incoming/...MOV` 并出现 `assetsd` `0 length JPG`。
  - 去掉 `!g_has_mic` 门控（只拦截 `ns <= 0 || ns > 4096` 或坏 PTS，正常麦克风帧原样放行）后，`t25` 同时跑通：
    - `mic=4`：`34.04 s` 请求、`33.89 s` 实际采样（`peak 5794/32768`、`0` 短读、`0` 错误）；
    - `inject_media.c` 成功拦掉 `ns=20671759` 巨型静音包，消除 `0 length JPG` 报错；
    - `t25_review_160s.png`（`3.70 MB`）正常打开清晰的全屏录像预览。
- **GPU IFPC 与 Wi-Fi STA PS**：
  - `drivers/gpu/hakios.adreno.c` 接入 IFPC 帧间断电（`adreno_ifpc=1` 默认开启，`=0` 回退），`t23–t25` 连续三轮零卡死、零恢复、零 SMMU 报错，停录后 GPU 温度从 `52.5°C` 回落到 `50.1°C`。
  - `hakios.sta.h` / `hakios.sta.c` / `hakios.apple80211.c` / `wifi/lx/src/lx_80211.c` 接入 `POWERSAVE` 与 `BSS_CHANGED_PS` 并重链 `ath11k.o`，待后续连 AP 实测吞吐与省电。

## 14. 2026-12-29 修复 `hakios.mic.c` 切模式死锁并复验 `mic=4`+`haptic=5` 录像（`t35`–`t40`）

- **问题现象**：`t35` 与 `t37`（含 `psci_idle=1`、`haptic=4/5` 与 `/dev/hakios-mic-tap`）在从「照片」切到「录像」后预览变黑（`123–127 KB`）、红框计时条不出现，`VideoRecordingInProgress -> true` 与 `h264enc: begin_session` 均未触发，`[find-media] total=0`。
- **二分与根因定位**：
  - `t37` 新增的 `AudioSource live buffer ns=940 pts=234.580 host=234.638` 证实开启 `mic=4` 后，`BWAudioSourceNode` 走的是实时有效音频缓冲，未进入 `mictap` 静音替换分支。
  - `t39` 还原精确 `t23` 基线（关闭 `psci_idle=1`、`haptic` 与 `bluetoothd` plist）仍复现黑屏预览，直接锁定为 `700a8247` 在 `drivers/audio/hakios.mic.c` 引入的**自死锁**：`for_darwin()` 在整个 `listen(true)` 录音循环期间持续持有 `mic_lock` 并轮询 `darwin_wants`，而 `mic_dev_open()` / `mic_dev_close()` 也尝试获取 `mic_lock`，导致切模式关闭 `/dev/hakios-mic` 时 `mediaserverd` 与内核线程相互等待。
- **修复**：将 `mic_dev_open()` / `mic_dev_close()` 改为无锁原子引用计数（`__atomic_fetch_add` / `__atomic_compare_exchange_n` / `__atomic_store_n(&darwin_wants, ...)`），保留 `/dev/hakios-mic-tap`（`minor 1`）独立游标，并在 `inject_media.c` 补充 `mictap` 打开失败 `errno` 日志与 `1.5 s` 空闲自动关闭。
- **纯 RAM 复验（`t40`，`mic=4` + `haptic=5` + `psci_idle=1`，`wrapper_exit=0`，`android_restore=1`）**：
  - 正常完成照片→录像切换（`the frames stopped (90)` → `begin_session 1920x1080` → `emitted #1 IDR 51676B (52.2 ms)`）；
  - `IMG_0001.MOV`：**`6,205,206 B`**（`ftypqt  `），poster `IMG_0001.JPG`：**`475,822 B`**，thumbnail `IMG_0001.THM`：**`3,903 B`**，`[find-media] total=4`；
  - `t40_recording_136s.png`（`7.1 MB`）正常显示 `00:00:08` 红底计时条与全彩取景，`t40_review_166s.png`（`4.0 MB`）正常显示回放画面；
  - `mic=4` 连续 `35.92 s` 实时采音（`peak 5567/32768`、`0` 短读），`haptic_status='ready taps=3 loops=5 cool=5 last_peak=900'`；录像期间原生 `0.5/1×/2` 变焦条仍可见，后续按需再隐。

## 15. 2026-12-29 修复增量构建树 `AK7314` 对焦漂移（`t41`）

- **问题根因**：用户在 `t40` 录像截图中发现 `1×` 画面模糊。核查 `mach.development.bcm2837` 符号与 `t23` 原始日志发现：增量构建树里的 `hakios.camera_mars.c`（Dec 16 旧副本）缺失仓库已提交的 `hakios.camera_ak7314_af.h` 与 `AK7314` 补丁，仍按 `DW9800` 寄存器/电源轨初始化，导致 **`t23`–`t40` 全部报 `camera: the lens motor does not answer with its supply on either: no focus in this session`**，马达未曾驱动。
- **修复**：将仓库 `drivers/camera/hakios.camera_mars.c` 与 `hakios.camera_ak7314_af.h` 同步至构建树并重编内核（确认 `AK7314 count: 5`、`DW9800 count: 0`）。
- **纯 RAM 复验（`t41`，`mic=4` + `haptic=5` + `psci_idle=1`，`wrapper_exit=0`，`android_restore=1`）**：
  - `camera: the AK7314 lens motor is active, the lens at 300`；
  - `hakios: camera: focus: the lens at 336 after 11 moves (sharpness 0.031)`；
  - 对比 `t40`，`t41` 照片态（`5.9 MB`）、录像态 `00:00:07`（`7.4 MB`）与回放态（`5.8 MB`）画面均锐利清晰；
  - `IMG_0001.MOV`：`4,451,254 B`（`ftypqt  `），`IMG_0001.JPG`：`523,508 B`，`IMG_0001.THM`：`5,765 B`；`h264enc` 首帧 IDR `37.7 ms`；`mic=4` `35.73 s`（`peak 5698/32768`）；`haptic_status='ready taps=3 loops=5 cool=5 last_peak=600'`。
  - **UI 边界**：确认原厂 iOS 16.5 多摄录像期间保留 `0.5 | 1× | 2` 变焦条（仅隐藏重复的原生 `1×` 圆钮），因此仓库已撤回录像期隐藏自定义胶囊条的改动。

## 16. 2026-12-29 后摄独立拍照闪光灯 `Flash=On` 实机复核（`t46`）

- **纯 RAM 复核（`t46`，`AK7314` + `torch=3`，`wrapper_exit=0`，`android_restore=1`）**：
  - 点击左上角闪电图标切至 `Flash=On`（界面显示黄色 `⚡` 图标与 `⚡ 实况` 标签）后按快门，实测完整状态机：
    - `254.825 s`：预闪 **`400/1000`**（约 `331 ms`）；
    - `255.156 s`：主闪 **`1000/1000`**（驱动上限 `125 mA`，约 `502 ms`）；
    - `255.658 s`：拍完**立即熄灭 `0`**，停机读回 `enable 0000, channels 0000, target 0000 (dark)`，电池温度 `34 C`。
  - 切前摄后 `0.5 | 1× | 2` 自动隐藏，左下角出现清晰后摄缩略图；高电流硬件频闪与前摄 Retina 白闪视觉抓帧待补。
