# 构建与离线验证

[返回项目首页](../README.md) · [板型约束](Hardware.md) · [验证范围](Validation.md)

## 原理

[检查脚本](../tools/check.py)只读取固定的 [Klipper 提交](https://github.com/ANYRAID/ANYRAID-KLIPPER/commit/81ed9dfb42b447d9dadb189e36d51c658d5b9772)。
它在新目录检出该版本，按原路径覆盖 [firmware/src](../firmware/src/) 中的文件，
应用 [Klippy 补丁](../host/klippy.patch) 并检查差异。原有 Klipper 检出和本地修改不会被写入。
常规测试在临时目录运行，退出时清理。构建不需要 USB、串口、设备配置或原厂固件。

## 本机测试

建议在 Linux 使用 Git、Python 3.9+ 和 GCC 或 Clang。以下命令均从仓库根目录执行。
原生测试只使用 Python 标准库。Windows 下可用 `python` 和 MinGW GCC，交叉编译使用 Linux。

```sh
python3 tools/check_sources.py
python3 tools/check.py --cc gcc
python3 tools/check.py --cc clang --sanitize
```

- [文件检查](../tools/check_sources.py)读取 Git 跟踪列表，检查允许的源码类型、UTF-8、LF 和 Markdown 行内链接的本地目标。新增文件须先暂存。
- [原生 C 回归](../tests/)直接编译固件函数，以模拟 SPI、I²C、定时器、GPIO 和队列验证触发、超时、四路停止回调、采样错误和停流尾帧。Clang 额外启用未定义行为检查。
- Python 回归覆盖静稳快照、样本新鲜度、告警、档位边界、相对置零与合成曲线。可单独执行 `python3 -B -m unittest discover -s tests -p test_boundaries.py`，无需下载依赖。
- 完整测试需要配套的 Klippy 源码，脚本通过 `PROBE_BUILD` 指向本次独立检出。不要将它指向正在运行的打印机目录。

已有包含固定提交的本地 Klipper 仓库时，可在各条构建命令加上 `--klipper` 参数。脚本按提交读取，忽略工作区当前分支。
下例第一条执行离线回归，第二条在尚不存在的目录保留展开后的源码，供检查或开发。

```sh
python3 tools/check.py --klipper ../ANYRAID-KLIPPER
python3 tools/check.py --klipper ../ANYRAID-KLIPPER --prepare ../probe-build-tree
```

`--prepare` 只生成源码检出，不运行测试。要保留展开目录，请放在仓库外或忽略的构建目录中。

## STM32F042 交叉构建

Ubuntu 24.04 使用系统 Python 及发行版软件包，和 [GitHub Actions](../.github/workflows/checks.yml) 一致。

```sh
sudo apt-get update
sudo apt-get install --no-install-recommends git make gcc clang \
    gcc-arm-none-eabi libnewlib-arm-none-eabi python3-cffi python3-serial \
    python3-can python3-greenlet python3-jinja2 python3-setuptools
/usr/bin/python3 tools/check.py --cross trial
```

| `--cross` 参数 | 输入配置 | 加速度触发 | 镜像上限 | 检查 |
| --- | --- | --- | ---: | --- |
| `trial` | [限时板](../configs/stm32f042-trial.config) | 开 | 21 KiB | 字典、禁用命令、模拟在线拒绝、离线文件输出 |
| `trial-control` | 同一限时板 | 关 | 21 KiB | 限时常量、命令差异、离线文件输出 |
| `eddy` | [涡流联合配置](../configs/stm32f042-eddy.config) | 开 | 24 KiB | 普通命令集、离线文件输出 |
| `control` | 同一涡流联合配置 | 关 | 24 KiB | 触发命令缺失、离线文件输出 |
| `guard` | [加速度配置](../configs/stm32f042.config) | 开 | 24 KiB | 加速度命令存在、涡流命令缺失 |

每个配置都在独立目录执行 `make olddefconfig` 和编译，检查镜像尺寸及实际生成的命令字典。
文件输出测试只向 [Klippy 的离线模式](../tests/probe_trial.py)提供 `M115` 和字典，要求生成非空数据流。
[试验板配置](../configs/trial.cfg)与[联合配置](../configs/eddy.cfg)只作解析样例。
对照构建仅用于发现编译和接口回归，禁止直接用于探针板。

## 结果判断

退出码为零表示所选检查通过。缺少提交时请先确认本地仓库包含指定版本，浅克隆可能缺失历史。
遇到命令字典不匹配，须从同一份代码和配置重新构建，不能沿用早期字典。
CI 在 PR、`develop` 和 `main` 上运行，不上传固件、命令字典、数据流或构建归档。
自动化结果与[硬件实测](Validation.md)分开记录。
