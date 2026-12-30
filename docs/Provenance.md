# 源码来源与修改说明

[项目首页](../README.md) · [构建说明](Building.md) · [许可全文](../COPYING)

本项目源自 [Klipper](https://github.com/Klipper3d/klipper) 的公开分支
[ANYRAID-KLIPPER](https://github.com/ANYRAID/ANYRAID-KLIPPER/tree/81ed9dfb42b447d9dadb189e36d51c658d5b9772)。
固定提交为 `81ed9dfb42b447d9dadb189e36d51c658d5b9772`。该版本提供通用调度、协议、
构建系统、平台库和 Klippy 基础代码。各文件的原作者及版权声明保留在源文件中，
构建所需的第三方库及其许可参见[基线的 lib 目录](https://github.com/ANYRAID/ANYRAID-KLIPPER/tree/81ed9dfb42b447d9dadb189e36d51c658d5b9772/lib)。

## 2026-12-29 至 2026-12-31 的修改

ANYRAID 贡献者将探针试验代码整理成独立源码项目，基于上述提交作出以下修改。

| 范围 | 修改 |
| --- | --- |
| [固件源文件](../firmware/src/) | 保留相对基线改动过的完整文件，含加速度触发、涡流错误与尾帧、触发同步、总线和引脚限制、F042 的时钟、USB 与限时回引导逻辑 |
| [Klippy 补丁](../host/klippy.patch) | 在基线的 `klippy/mcu.py` 和 `klippy/extras/ldc1612.py` 上增加限时版在线拒绝、文件输出兼容和样本检查 |
| [主机算法](../host/) | 整理独立静稳与相对校准算法，修正新鲜度边界计算的浮点误差 |
| [配置](../configs/)、[测试](../tests/)与[工具](../tools/) | 分离测试夹具，增加临界值回归、独立构建和命令字典检查 |

在[独立准备的目录](Building.md)运行 `git diff --stat` 和 `git diff -- src klippy` 可审阅实际覆盖和补丁。
本仓库不包含原厂固件、引导镜像、标定区副本或完整打印机配置。

本项目按 GNU GPL 第 3 版分发，不附带任何适销性或特定用途适用性保证。
