# ANYRAID-PROBE

[English](#english) · [简体中文](#简体中文) · [CI](https://github.com/ANYRAID/ANYRAID-PROBE/actions/workflows/checks.yml) · [GPLv3](COPYING)

## English

Experimental Klipper firmware for a USB probe built around the STM32F042,
ADXL345 accelerometer and LDC1612 inductance converter. The MCU checks
acceleration locally and reports the quality of eddy-current samples.
The Python tools select a drive setting and estimate a stationary frequency
reference from recorded observations.

**Source only.** The trial profile requests a return to the bootloader after
about 30 seconds. It cannot restore the previous application by itself.
The patched host refuses a live trial connection. Do not use these test
configurations for homing, leveling, printing or collision protection.
No mechanical stopping distance or displacement accuracy has been established.

With Git, Python 3.9+ and GCC installed, run the offline suite from the repository root.

```sh
python3 tools/check_sources.py
python3 tools/check.py
```

The runner fetches a pinned public Klipper revision into a temporary directory.
Pass `--klipper /path/to/local/klipper` to use an existing Git object database
without network access. See the [build guide](docs/Building.md) for ARM tests.

## 简体中文

ANYRAID-PROBE 是基于 Klipper 的 STM32F042 探针实验项目，研究如何在同一块扫描板上
检测加速度触发、筛除异常涡流样本，并在每次静止采集时重新确定相对频率零点。

> **仅提供源码与离线测试。** 限时版约 30 秒后请求返回引导程序，恢复原应用还需要外部程序。
> 配套主机拒绝在线配置限时版。请勿用于归零、调平、打印或防撞。
> 本项目未验证动态测距精度、碰撞阈值或停车距离。

| 组件 | 从哪里开始 |
| --- | --- |
| 探针固件 | [加速度判定](firmware/src/sensor_adxl345.c) · [涡流采样](firmware/src/sensor_ldc1612.c) · [触发同步](firmware/src/trsync.c) |
| 主机算法 | [静稳检查、选档与相对置零](host/admission.py) · [相对位移曲线复算](host/eddy_reference.py) |
| 主机适配 | [Klippy 补丁](host/klippy.patch) · [离线配置](configs/) |
| 验证 | [构建与自动化测试](docs/Building.md) · [历史样板数据与局限](docs/Validation.md) |
| 设计 | [硬件约束与恢复边界](docs/Hardware.md) · [采样协议与校准判据](docs/Protocol.md) |

本仓库独立维护探针改动。构建脚本从 [ANYRAID-KLIPPER 固定版本](https://github.com/ANYRAID/ANYRAID-KLIPPER/tree/81ed9dfb42b447d9dadb189e36d51c658d5b9772)
取通用源码，在隔离目录中应用改动。无需访问开发分支或私有仓库。
`host/` 中的算法接受调用方提供的记录，仓库不含实机采集服务、原厂协议实现或设备备份。

### 快速验证

安装 Git、Python 3.9 及以上版本和 GCC 后，在仓库根目录执行上方两条命令。
第一条检查文件格式和文档链接，第二条运行 Python 回归并编译执行模拟硬件的 C 测试。
两条命令均不访问打印机。首次使用默认方式需要访问 GitHub。

### 许可与协作

本项目按 [GNU GPLv3](COPYING) 分发，保留 [Klipper](https://github.com/Klipper3d/klipper)
及各贡献者版权。详见[来源与修改说明](docs/Provenance.md)、[贡献流程](CONTRIBUTING.md)
及[变更记录](CHANGELOG.md)。
