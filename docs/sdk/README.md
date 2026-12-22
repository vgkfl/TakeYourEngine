# 模块 SDK

[ModuleSdk](../../engine/sdk/ModuleSdk/) 提供接口、类型和模块支持代码。由 CMake 目标 `TYE::ModuleSdk` 传递公开头，避免依赖内核私有头文件。
先读[内核与模块的协作方式](../architecture/KernelDesign.md)，再参考[标准项目的独立构建](../guides/EmptyProject/README.md)。
模块清单中的身份、类别和依赖与项目选择的插件分别维护。
