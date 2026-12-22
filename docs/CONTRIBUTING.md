# 贡献指南

- 报告缺陷时提供版本或提交、平台和工具链、复现步骤、实际与预期结果，以及必要日志。[GitHub Issues](https://github.com/vgkfl/TakeYourEngine/issues)
- 涉及公开接口、项目数据格式或跨模块行为的变更，先在 Issue 说明目标、兼容影响和计划验证的行为。
- 从目标分支创建工作分支。尽量让一个 PR 只解决一个问题，并在描述里说明改了什么、怎样验证、哪些场景还有待验证。
- 把实现、相关测试和接口说明放在同一个 PR 中。提交可复现的最小测试输入，构建产物和测试日志可随 Issue 或 PR 附上。

使用[构建指南](getting-started/BUILDING.md)配置环境。文档改动可运行 `git diff --check`。修改 SDK、资源或 World 生命周期时，选择能覆盖实际调用和失败恢复的回归测试。

模块之间通过公开 SDK 和 C ABI 接入。修改已有机制前先定位负责它的模块，并遵循[构建指南](getting-started/BUILDING.md)中的目录和验证约束。参与讨论时请遵守[社区行为准则](CODE_OF_CONDUCT.md)。
