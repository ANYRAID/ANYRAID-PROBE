# 参与开发

从最新的 `origin/develop` 建立独立任务分支和工作树。请将下面的示例名称换成任务名。

```sh
git status --short --branch
git fetch origin --prune
git worktree add -b devac/probe-example ../probe-example origin/develop
```

在任务工作树中按[构建文档](docs/Building.md)运行检查。变更固件时同时覆盖启用和关闭功能的构建，
变更协议时同步更新[协议文档](docs/Protocol.md)及拒绝路径测试。依赖升级时核对基线差异并重跑全部检查。

- 提交主题和正文使用中文，可保留英文类型、作用域及代码标识符。提交前确认贡献来源及 GPLv3 兼容性，使用 `git commit -s` 签署。
- 仅提交可审阅的源码、配置、文档及离线测试。请勿附带编译产物、原厂文件、标定备份、设备标识、凭据或未脱敏日志。
- 先向 `develop` 提交 PR，说明改动、运行过的检查和未验证事项。通过检查并合入后，确认集成分支的检查结果，再从 `develop` 向 `main` 提交 PR。
- 两个分支都要求 `Native tests` 和 `STM32F042 tests` 成功，并解决所有审阅讨论。禁止强推或删除这两个分支。
- `main` 是公开源码主线。合入代码不代表发布固件或完成实机验收。测试脚本应保持离线，不执行刷写、加热或运动操作。
