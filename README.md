
# TYE

[文档目录](docs/README.md) · [内核设计与实践](docs/architecture/KernelDesign.md) · [快速构建](docs/getting-started/BUILDING.md) · [贡献指南](docs/CONTRIBUTING.md)

C++20 模块化引擎与 SDK。TYE 通过运行时模块组装 World、资源和调度能力，项目可以用 C++ 编写模块和玩法。仓库提供模块 ABI、配套 SDK 和示例项目模板。

目前桌面编辑器使用 macOS、SDL3 和 Metal。下面的内核构建可独立验证 Host、默认启动方式和内核测试，无需准备编辑器资产或相邻项目。Windows 和 Linux 桌面编辑器仍待验证。

[内核设计与实践](docs/architecture/KernelDesign.md)介绍 TYE 的启动方式、默认静态层和模块分工，并通过变换传播与局部热更的流程图，讲解命令调度、运行时变更和诊断。

## 快速开始

在 macOS 安装 Xcode Command Line Tools，并准备 Git、CMake 3.20+ 和 Python 3.9+。从仓库根目录运行以下命令。已有 oneTBB 2023.1.0 源码时，可以直接在配置命令中指定它的路径。

```sh
git clone --depth 1 --branch v2023.1.0 https://github.com/uxlfoundation/oneTBB.git .cache/third-party/onetbb
cmake -S . -B .build/kernel -DCMAKE_BUILD_TYPE=Release \
  -DTYE_KERNEL_PACKAGE_ONLY=ON \
  -DTYE_ONETBB_SOURCE_DIR="$PWD/.cache/third-party/onetbb"
cmake --build .build/kernel --target kernel_package_checks --parallel 4
ctest --test-dir .build/kernel --output-on-failure
```

完整引擎的依赖、模块与 SDK 构建请见[构建指南](docs/getting-started/BUILDING.md)。

## 仓库结构

| 目录 | 内容 |
| --- | --- |
| `engine/` | `source/` 内核与 Host、`sdk/` 公共接口、`config/` 内核配置 |
| `modules/` | `core/` 核心模块、`launcher/` 启动模块、`ordinary/` 通用模块 |
| `packages/` | 每个插件一份 `plugin.json`，配套源码和运行时模块随包维护 |
| [hub/](docs/hub/README.md) | 启动器项目、图标、暂存脚本与 Hub 测试 |
| `templates/` | `EmptyProject` 是公开的空白项目模板 |
| `tools/` | 构建、代码生成、诊断、打包、项目、编辑器与维护工具 |
| `tests/` | 内核、模块、插件、集成和外部工程测试，以及基准、诊断与夹具 |
| `cmake/` | 内核、模块、包、第三方依赖和 SDK 安装规则 |
| [docs/](docs/README.md) | 开发指南、架构与验证资料 |

仓库内模块按 engine/、modules/ 和 packages/ 归类。使用 Ninja 时可直接选择 [CMake 预设](docs/getting-started/BUILDING.md#cmake-预设)。

## 参与贡献

GitHub Issues 用于报告缺陷和讨论功能。提交改动前请阅读[贡献指南](docs/CONTRIBUTING.md)，安全问题请遵循[安全政策](docs/SECURITY.md)。

本项目当前版本采用 [MIT + NO CLAUDE License（MITNC-1.0）](LICENSE)。在此之前发布的版本继续适用其各自附带的许可证；第三方代码、字体与素材适用各自随附的许可证和声明。
