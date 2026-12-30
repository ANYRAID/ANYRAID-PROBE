# 试验板采样协议

[硬件约束](Hardware.md) · [验证记录](Validation.md)

以下字段采用 Klipper MCU 字典格式，用于核对离线测试与采集记录。
`oid` 标识板内对象。文中的板端时钟均以 48 MHz 计数，不能直接与其他板的时钟相减。
限时构建中的采集窗口须位于同一次启动的 30 秒内。

## ADXL345 触发与静稳

[加速度计实现](../firmware/src/sensor_adxl345.c)将一次判定绑定到一个
[同步对象](../firmware/src/trsync.c)。该对象须处于可触发状态，已设置未来的到期时刻，
且到期原因为 4。加速度批采和触发互斥，触发期间独占 SPI。

```text
adxl345_guard oid=%c trsync_oid=%c session=%u baseline=%i threshold=%hu consecutive=%c
query_adxl345_guard oid=%c
adxl345_guard_state oid=%c session=%u active=%c reason=%c fault=%c clock=%u samples=%u z=%i quiet=%c sample_clock=%u ready=%c query_clock=%u last_unquiet=%u
```

| 参数 | 含义 |
| --- | --- |
| `session` | 同一传感器对象内严格递增的非零会话号。复位后须重新确认对象和会话归属 |
| `baseline` | 本次静止基线，范围 −4096 至 4095，单位为芯片 Z 轴原始计数 |
| `threshold` | 绝对偏差阈值，范围 1 至 4095，单位同上 |
| `consecutive` | 连续达到或超过阈值所需的有效样本数，范围 1 至 4 |

板端检查芯片身份、配置和三轴零偏移，在旁路模式清空 FIFO 并丢弃一次完整读数。
定时器每 500 µs 唤醒任务，任务通过 SPI 取样。空 FIFO 不计数。
前四个新样本只要有一点达到或超过阈值，本轮即因启动不稳终止。
之后按连续点数判断命中，低于阈值时连续计数归零。
有效样本提交后，失采期限推迟至该时刻后 4 ms。中断、任务调度与跨板传输均会影响实际延迟。

### 状态判读

- `samples` 为已处理样本数，`z` 为最近的 Z 原始值。`sample_clock` 记录板端提交时间，
  `query_clock` 记录查询快照时间，`clock` 记录结束回调时间。三者都不能定位机械接触的起点。
- 静稳要求绝对偏差不超过 16 个计数，且严格小于阈值的四分之一。
  `quiet` 最多计 8 点。偏差越界或相邻提交间隔达到 2 ms 时重新计数，
  `last_unquiet` 保留最近中断的样本序号。
- `ready=1` 要求连续 8 个静稳点、配置有效、会话仍活动、无待处理轮询、
  FIFO 空，且最近提交距查询不足 2 ms。
  主机的 [quiet_pair](../host/admission.py) 还会核对同一会话的两次查询、
  时钟与样本数的推进、静稳历史和传输耗时。计入查询往返，最后一次再计入判定耗时，
  两次样本年龄均须小于 2 ms。此计算未覆盖芯片内部的转换与排队时间。

终态的 `reason` 常用值为 1（触发）、2（主机请求）、4（同步到期）、5（传感器故障）。
`fault` 为独立字段，0 表示未报告故障，1 至 6 依次表示配置异常、FIFO 异常、
数据帧异常、失采、外来触发原因冲突和启动不稳。

只有会话匹配、`active=0`、`reason=1`、`fault=0` 且同步终态一致，才能认定板端命中。
同步对象在处理显式 `trsync_trigger` 之前拒绝重启。主机仍须核对各板的首个终态与回复，
任何单板命中或静稳快照都不足以建立机器坐标。

## LDC1612 采集与停流

[涡流前端](../firmware/src/sensor_ldc1612.c)要求试验模式下的 `ERROR_CONFIG` 为
`0xf8fd`。采集期间，竞争的原始 I²C 请求返回 NACK，避免读操作清除锁存的错误。

```text
query_ldc1612 oid=%c rest_ticks=%u
sensor_bulk_data oid=%c sequence=%hu data=%*s
ldc1612_rejected oid=%c sequence=%hu index=%c errors=%c raw=%u
ldc1612_stopped oid=%c stream=%hu frames=%hu possible_overflows=%hu faults=%hu
```

`rest_ticks` 为非零时表示轮询周期，为零时结束采集。每次新采集递增 `stream`，
数据帧的 `sequence` 从零开始。每帧最多 48 字节，每个原始字为 4 字节大端序。
停流时撤销定时器、复核状态、补读待取值并送出尾帧，最后上报终态。
末次补读仅供审计，不能产生有效命中。

- `faults` 的第 0 至 5 位对应 STATUS[13:8]。第 6 至 9 位依次表示原始字越界、
  I²C 错误、样本与错误编码冲突、可能溢出。
- 数据字在有效范围内而 STATUS 告警时，`ldc1612_rejected` 单独保留原始值及其帧内位置。
  诊断记录不得回填为有效采样。
- [check_stream](../host/admission.py) 核对流号、对象、帧数、连续帧序、尾帧长度、
  起止静稳历史和原始字范围 `1..0x03ffffff`。缺帧、错误、可能溢出或静稳中断均导致整窗拒收。

## 主机相对校准

[calibrate](../host/admission.py) 由调用方提供 `survey` 与 `acquire` 两个回调。
算法本身不连接设备。调用方负责采集独占、窗口首尾的静稳复核以及完整的数据帧检查。

1. `survey(code)` 按 20、19、18、17 递减返回实际档位和每档至少 12 对状态与原始字。
   高、低振幅告警之间须有连续至少两档无告警。取中间档，偶数时偏向较低电流。
2. `acquire(code, index, reference)` 在同一档位提供四个相互独立的静止窗口。
   每窗至少 120 点，采样率须在 370 至 420 Hz 之间，四窗板温跨度不超过 0.75 °C。
   前两窗以中位数确定零点，第三窗独立检查，第四窗带入冻结的参考值复核。
3. 原始字乘以 `24000000 / 2^28` 得到频率（Hz）。静态筛查带取 50 Hz 与
   `6 × 1.4826 × MAD` 中较大者，超过 150 Hz 就拒收。MAD 为训练样本相对零点的绝对偏差的中位数。
   任一点偏差超出筛查带，或任一窗口的中位数偏差超过半个筛查带，本轮均无有效参考值。

结果表示本次工况下的相对频率。换算为位移还需要独立的运动测量，
[相对曲线复算工具](../host/eddy_reference.py)的测试仅使用合成数据。
