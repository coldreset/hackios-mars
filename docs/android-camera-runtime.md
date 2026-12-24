# Android 相机运行原理与实现（mars / SM8350 实机 trace 记录）

数据来源：本机 Android 13（kernel `5.4.233-qgki-gbb70cde46897`，adb `<device-serial>`）在用户实际操作
（后置拍照 → 0.6x/1x/2x/5x 变焦 → 录像 → 切前置拍照 → 切回后关闭相机）期间的 tracefs kprobe + clk/regulator/gpio 事件。

- 原始 trace：`trace_usercam.txt`（8,728,284 B，83,941 行，时间 89.52 s – 197.30 s）
- 采集脚本：`trace_usercam.sh`（2 分钟多轮采集，kprobes：`cam_cci_read`、`cam_cci_i2c_write`、`cam_cci_set_clk_param`、`cam_sensor_match_id`、`cam_actuator_apply_settings`、`cam_actuator_apply_request`；事件：gpio_value/gpio_direction、clk_enable/clk_disable/clk_set_rate、regulator_enable/disable/set_voltage）
- 分析脚本：`an_cam1.py` … `an_cam5.py`、`show_sensor_map.sh`
- Android 侧符号地址不可读（kptr_restrict=2），全部用 kprobe 按符号名抓取；su 在 `/debug_ramdisk/su`（Magisk）

## 1. 软件栈：从 App 到传感器

```
Camera 应用（Camera2 API）
  └─ cameraserver（android.hardware.camera3.provider）
       └─ camera provider 进程 android.hardware.camera.provider@2.4-service_64（pid 1052，comm cameraserver）
            └─ 厂商 HAL（CamX/CHI：HWL、CHI 节点、3A、流管理、多摄/变焦决策）
                 └─ 内核 camera techpack（camera.ko）
                      ├─ cam_sensor：传感器电源（vreg/gpio）、CCI 读写、probe
                      ├─ cam_cci：CCI I2C 控制器（2 个控制器 × 2 个 master）
                      ├─ cam_actuator / cam_eeprom / cam_ois：对焦马达、EEPROM、防抖
                      ├─ cam_csiphy / cam_isp（CSID、IFE、VFE）：MIPI 物理层与图像前端
                      ├─ cam_cpas：相机时钟/带宽投票（cam_cc_* 时钟、GDSC、总线）
                      └─ cam_smmu：I/O 页表，把帧缓冲映射给硬件
                 └─ 硬件：CSIPHY → CSID/IFE → BPS → IPE → JPEG → DDR
```

trace 里可看到的调用点：
- HAL 下发配置 → `cam_sensor_*` 的 ioctl，最终落到 `cam_cci_i2c_write`（cmd=6 普通写、cmd=8 突发写）和 `cam_cci_read`（cmd=5）
- 每次 CCI 事务前都会调用 `cam_cci_set_clk_param`（按 `i2c_freq_mode` 设置 I2C 时序，仅第一次或模式变化时真正写寄存器）
- 对焦：`cam_actuator_apply_settings`（282 次）与 `cam_actuator_apply_request`（2518 次，每个 AF 帧都会来）
- 开关电：Android regulator/clk framework 的 `regulator_enable/set_voltage`、`clk_enable/clk_disable`、`gpio_value` 事件

## 2. 开机 probe（本次开机 8.5 s 左右）

dmesg（本次开机，Android 正常）：

```
[ 8.506135] CAM_INFO: CAM-SENSOR: cam_sensor_driver_cmd: 811 Probe success,slot:0,slave_addr:0x20,sensor_id:0x8e2   ← wide S5KGN2
[ 9.333401] … slot:1,slave_addr:0x20,sensor_id:0x3142   ← front
[ 9.513602] … slot:2,slave_addr:0x20,sensor_id:0xd42    ← ultra
[ 9.799834] … slot:3,slave_addr:0x6c,sensor_id:0x841    ← tele
```

vendor 源码路径（`m_cam_sensor_core.c`）确认 probe 流程：
`CAM_SENSOR_PROBE_CMD` → `msm_camera_fill_vreg_params`（按 `pwrup`/`pwrdn` 表填 vreg 参数）→ `cam_sensor_power_up`（按模块表顺序开电、拉 reset、开 MCLK）→ `cam_sensor_match_id`（`camera_io_dev_read` 读寄存器 0 的两字节 ID 比较掩码）→ 成功打印 `Probe success` → `cam_sensor_power_down`。

`cam_sensor_match_id` 只做一次 CCI 读，无额外写操作；`cci_client->sid = slave_addr >> 1`，所以日志里 `slave_addr:0x20` 是 8-bit 地址，线上 7-bit 地址为 `0x10`。地址类型 2（16-bit 寄存器地址）、数据 2 字节。开机 probe 和后面用户打开相机 app 用的是同一套电源表（模块 bin `camera-s5kgn2.tab`）。

## 3. 供电与时钟：wide 的一次完整上电（trace 实测）

设备树（`mars-sm8350-camera-sensor.dtsi` 与 live DT）：

| 供电名 | 来源 | 电压 | 开关 |
|---|---|---|---|
| `cam_vio` | PM8008i LDO5 | 1.8 V | I2C 寄存器（regulator@i2c 0x9） |
| `cam_vdig` | `camera_wide_dvdd_ldo`（TLMM gpio175） | 1.1 V | GPIO 高有效（regulator-fixed） |
| `cam_vana` | `camera_wide_vana_ldo`（TLMM gpio12） | 2.2 V | GPIO 高有效（regulator-fixed，无 vin） |
| `cam_vaf` | PM8008i LDO7 | 3.104 V | I2C |
| `cam_v_custom1` | PM8008i LDO6 | 3.104 V | I2C |
| `cam_bob` | PM8350C BOB | 3.304 V | RPMh 资源投票（bobc1） |
| `cam_clk` | camcc MCLK1（gpio101） | 19.2 MHz | 时钟框架 |

trace 时间点（pid 12353 = provider，第二次上电 125.35 s）：

| 时间 (s) | 事件 |
|---|---|
| 125.354111 | `gpio_direction 409 in` = gpio101（MCLK 脚）先设输入（高阻） |
| 125.354153 | `gpio_value 324 (gpio16) = 0`、方向 out → **传感器 reset 拉低** |
| 125.354640 | `regulator_set_voltage pm8350c_bob 3304000` |
| 125.355630 / 125.359892 | `pm8008i_l6` 设 3104000 / enable |
| 125.381529 / 125.385425 | `pm8008i_l7` 设 3104000 / enable |
| 125.392923 | `regulator_set_voltage pm8350c_s1 (1870000–1952000)` |
| 125.394260 / 125.397372 | `pm8008i_l5` 设 1800000 / enable |
| 125.402066 | `regulator_enable pm8350c_l7`（L7C，`camera_wide_dvdd_ldo` 的父供电） |
| 125.403637 | `regulator_enable camera_wide_dvdd_ldo` → `gpio_value 483 (gpio175) = 1` |
| 125.404462 | `regulator_enable camera_wide_vana_ldo` → `gpio_value 320 (gpio12) = 1` |
| 125.407252 | `gpio_value 324 (gpio16) = 1` → **释放 reset** |
| 125.409540 / 125.409555 | `clk_enable cam_cc_mclk1_clk_src` / `cam_cc_mclk1_clk`（19.2 MHz） |
| 125.415784 / 125.415798 | `clk_enable cam_cc_cci_0_clk_src` / `cam_cc_cci_0_clk` |
| 125.416049 | 第一条 `cciwrite cmd=6 sid=16 fq=3 mst=1` → `cam_cci_set_clk_param` |

要点：
- **PM8008i 是外部可编程 LDO**：挂在自己的 I2C（gpio0/1）。芯片使能靠 PM8350C 的 GPIO3 拉高以及 MISC_CHIP_ENABLE（0x0950 bit0=1）；LDO 通过 VSET_LB/UB、MODE_CTL、ENABLE 寄存器开关。Android 用 regulator framework 驱动，ftrace 可见 i2c-2 地址 `009`（PM8008i）与 `008`（PM8008i chip）的寄存器写，例如 LDO6：写 0x4540/0x4541 = 3104 mV（寄存值为 0x0c20）、读 mode 0x07、写 ENABLE 0x80，读 STATUS1=0x87（ready）。
- **reset 与 MCLK 顺序**：先把 reset 拉低并保持整个上电过程，供电稳定后释放 reset（gpio16=1），随后才开 MCLK（19.2 MHz）；最后才开 CCI 控制器时钟并发起第一条 I2C 事务。
- 三颗后摄（wide/ultra/tele）与前置（front）都是同一套模式，各自用不同的 MCLK、GPIO 和电源。

### 3.1 时钟树（camcc / gcc）

- `cam_cc_mclk0/1/2/5`：给 4 颗传感器提供 19.2 MHz MCLK（DT `clock-rates = <19200000>`），trace 中没有 mclk 的 set_rate，频率在设计时就固定；MCLK 引脚是 TLMM `cam_mclk` 功能（gpio101/105/102/100），4 mA、无上下拉。
- `cam_cc_cci_0_clk`、`cam_cc_cci_1_clk`：CCI I2C 控制器时钟。按 `i2c_freq_custom_cci0` 的 `cci-clk-src = <37500000>` 配置为 37.5 MHz（在 camcc 里由 PLL0 out_even 派生），I2C 时序（thigh/tlow 等）按 custom mode 写入 CCI 寄存器。
- 相机子系统还有 GDSC（`cam_cc_titan_top_gdsc`、`cam_cc_bps_gdsc`）、`gcc_camera_hf_axi_clk` / `gcc_camera_sf_axi_clk`、`cam_cc_slow_ahb` / `cpas_ahb` / `core_ahb`、`cam_cc_camnoc_axi_clk`、`cam_cc_fast_ahb_clk_src` 以及 ISP 侧 `cam_cc_ife_0/1/2_*`、`cam_cc_bps_*`、`cam_cc_ipe_0_*`、`cam_cc_jpeg_*` 等；这些在平台上电时一次性打开，之后按分辨率/帧率用 `clk_set_rate` 动态调频（trace 里 bps 400→600 MHz、ipe 525–700 MHz、pll1 1050–1400 MHz 等）。
- Camera 电源域：`cam_cc_titan_top_gdsc` 打开后，camcc 与 camnoc 才能工作；`cam_cc_pll0`（给 CCI/camnoc 供电的 600 MHz/1200 MHz 源）在首次打开相机时锁定。

## 4. CCI 总线与协议

SM8350 有 2 个 CCI 控制器、每个 2 个 master，共 4 条 I2C 总线（占 8 个 TLMM 脚，均 `cci_i2c` 功能、上拉 + 4 mA）：

| DT pinctrl 组 | 引脚 | 对应控制器 / master |
|---|---|---|
| `cci0_active` | gpio107/108 | CCI0 master 0（front） |
| `cci1_active` | gpio109/110 | CCI0 master 1（wide） |
| `cci2_active` | gpio111/112 | CCI1 master 0（ultra） |
| `cci3_active` | gpio113/114 | CCI1 master 1（tele） |

**寄存器与队列**（`cci_cam_cci_hwreg.h` / `cci_cam_cci_core.c`）：

- CCI 基址 `0xac4f000`，版本寄存器读得 `0x10070000`。
- 硬件命令队列：基址 = `0x300 + master*0x200 + queue*0x100`；每队列 `EXEC_WORD_CNT`(+0x00)、`CUR_WORD_CNT`(+0x04)、`LOAD_DATA`(+0x10)；`QUEUE_START`(0x08) 写 `1 << (master*2 + queue)` 触发。
- 命令字（`cam_cci_calc_cmd_len`/`cam_cci_data_queue`）：
  - `SET_PARAM`：`1 | sid<<4 | retries<<16 | id_map<<18`
  - `LOCK(6)` / `UNLOCK(7)`（队列互斥）
  - `WRITE_DISABLE_P(11) | addr_type<<4` + 寄存器地址字节（大端）
  - `READ(10) | num_byte<<4`
  - 普通写 `WRITE_DISABLE_P`；突发写 `WRITE_BURST`（cmd=8）
- 读流程：写 SET_PARAM→LOCK→地址→READ→UNLOCK，写 EXEC_WORD_CNT，写 QUEUE_START，等 `RD_DONE` 中断；读 `READ_BUF_LEVEL` 须等于 `num/4+1`；从 `READ_DATA` 取数据，**首字节是 sid，跳过**。
- vendor `cam_cci_read` 固定使用 **QUEUE_1**（不是 QUEUE_0）。
- 读/写函数入口都会先调 `cam_cci_set_clk_param`：按 `i2c_freq_mode`（枚举 0 标准 100k / 1 fast 400k / 2 fast+ / 3 custom）设置 M0/M1 的 SCL_CTL、SDA_CTL_0/1/2、MISC_CTL 五个寄存器；同一模式下后续事务只做引用计数。

**Android 实际用的 mode**（kprobe 抓到的 `fq` 字段）：

- wide/front/ultra/tele 传感器的寄存器读写都是 **`fq=3`（I2C_CUSTOM_MODE）**，`dq/dtype` 按寄存器类型；
- DT `&i2c_freq_custom_cci0`：`hw-thigh=16, hw-tlow=22, hw-tsu-sto=17, hw-tsu-sta=18, hw-thd-dat=16, hw-thd-sta=15, hw-tbuf=24, hw-scl-stretch-en=1, hw-trdhld=3, hw-tsp=3, cci-clk-src=<37500000>` → SCL 约 37.5 MHz/(16+22) ≈ 987 kHz，且**使能 clock stretching**。
- EEPROM（wide 侧 0x50，sid=80，同一 master 1）、AF 马达等也用各自 fq 配置（如 OIS/actuator 上 fq=2）。

## 5. 用户操作期间的会话时间线（trace 实测）

MCLK 开关点（`clk_enable` / `clk_disable`）：

| 时钟 | 开 | 关 |
|---|---|---|
| mclk1 (wide) | 125.41 → 151.90；152.04 → 167.00；167.08 → 173.48；173.61 → 176.67 |（另在 89.5 前已开，117.83 关） |
| mclk2 (ultra) | 125.48 → 151.84；167.18 → 173.44；173.66 → 176.64 |（89.5 前已开，117.78 关） |
| mclk0 (tele) | 125.50 → 151.85；167.19 → 173.45 |（89.5 前已开，117.80 关） |
| mclk5 (front) | 176.84 → 184.67 |（首次） |

解读：
1. **打开相机后，HAL 会把后置三颗（wide + ultra + tele）一起上电**（125.36–125.50 s 内依次完成），此后它们常开；用户的 0.6x/1x/2x/5x 变焦是在已上电的三颗里由 HAL 切换用哪一颗出流（stream on/off），没有重新走电源表。
2. 期间多次整体下电再上电（151.84–152.04、166.99–167.19、173.44–173.66 s），对应模式切换/录像开始结束等导致 HAL 重建 pipeline 的场景。
3. **切前置**：176.64–176.67 s 三颗后摄全部下电；176.84 s 前置上电（mclk5、cci_0、front dvdd/vana 都由 gpio93 控制、pm8008i_l5、pm8350c_l7），184.67 s 关闭下电。
4. 每次会话内 CCI 事务持续不断：配置寄存器写（cmd6）、突发写（cmd8）、读状态/寄存器（cciread cmd5，如 `addr=2 num=2`），AF 的 `apply_request/apply_settings` 贯穿始终。

## 6. 数据通路

Sensor（S5KGN2 等）→ MIPI C-PHY（wide 3 trio，DPHY 其它）→ CSIPHY（csiphy0/1/2/5 对应 tele/wide/ultra/front）→ CSID/IFE（VFE）→ camnoc → DDR（或 BPS Bayer 处理）→ IPE 图像后处理 → JPEG 编码 → 输出。每帧由 request manager 调度；曝光/增益/AF 的寄存器通过 CCI 在帧间写入；分辨率/帧率变化时通过 `clk_set_rate` 改 ISP 时钟，通过 regulator 开关 GDSC。带宽/时钟投票走 cam_cpas。

## 7. 与 HakiOS 现有 `camera_mars.c` 的对照

已逐项核对一致（Android trace 值 ↔ HakiOS 驱动写入值）：

| 项目 | Android | HakiOS |
|---|---|---|
| 电源顺序 | bob 3304 → L6 3104 → L7 3104 → S1 1880 → L5 1800 → L7C → gpio175(dvdd) → gpio12(vana) → reset gpio16=1 → mclk1 → cci0 | 相同（LDO6/7/5 + gpio175/12 + reset + titan GDSC + mclk） |
| 电压 | bob 3304000, l6/l7 3104000, s1 1870000–1952000, l5 1800000, L7C on | bobc1 3304, ldoc6/7 3104, smpc1 1880, ldoc7 3008, ldoc5 1800（均在范围内） |
| MCLK | 19.2 MHz（TCXO 源），cam_cc_mclk1 | 19.2 MHz，RCG 0x100001 |
| pinctrl | gpio16/12/175: gpio 功能、bias-disable、2 mA；gpio101: cam_mclk、4 mA；CCI 脚 109/110: cci_i2c、上拉、4 mA | 相同 |
| 复位 | gpio16 0 → 1（reset 低有效） | 相同 |
| CCI 控制器 | cci0 时钟开（37.5 MHz 源）、custom 时序、clock stretch、queue1 读 | 已补 PLL0/camnoc/fast_ahb/cci_0 与 custom timing |
| 总线 | 109/110 上设备 0x0c/0x3e/0x50/0x58 应答，wide 0x10 应答 | 同样 4 个地址应答，**0x10 不应答（NACK）** |

差异/未解项：软件可见项全部相同，但 HakiOS 下 wide 0x10 地址字节始终 NACK（bit-bang 100/500k 与 CCI 硬件队列 M1Q0/M1Q1 均如此）。已排除：供电/电压/时序、复位脉宽、MCLK、pinctrl 配置、CCI 控制器时钟与队列编码、RPMh 投票与 TCS 槽、共享时钟（`use-shared-clk` 无消费者）、`mmcx.lvl`（cmd_db 不存在）。剩余疑点在 Android 侧尚无观测手段的硬件状态（strap、模块内部状态、其他子系统残留等）。

## 8. 附：trace 事件统计

- 事件总数：clk_disable 31,121；clk_enable 31,027；regulator_set_voltage 7,739；cciclk 3,672；cciwrite 2,896（cmd6 2,190 / cmd8 706）；actreq 2,518；clk_set_rate 2,035；regulator_disable 893；regulator_enable 877；cciread 776（全 cmd5）；actapply 282；gpio_value 53；gpio_direction 20
- CCI 两控制器 dev 指针：`0xffffff9698bba080`（2,541 次，89.54–184.66）；`0xffffff968cf9c080`（1,131 次，91.50–176.64）
- wide（sid=16, fq=3, mst=1）写 957+294 次、读在 125.99/143.09/152.40/167.47/173.97 等时刻出现；front（sid=16, fq=1, mst=0）写 116 次；tele（sid=54=0x36, fq=3, mst=1）写 244 次。
