# 构建 TYE

## 内核

从首页的快速开始构建和测试内核。这条路径需要 CMake 3.20+、C++20/C17 工具链、Python 3.9+ 和 oneTBB 2023.1.0。macOS 还需要 Objective-C++ 工具链。CMake 配置使用已准备的依赖文件。

内核单独发布时，可用 `python3 tools/packaging/package_kernel.py --help` 查看打包命令。它会构建和验证可安装的 Host、默认 StartMethod 与依赖。发布包内的许可证与原生库一起分发。

## CMake 预设

从仓库根目录使用 CMake 3.20+ 和 Ninja。准备好下表所列依赖后，依次运行三条命令；替换预设名即可切换目标。VS Code 的 CMake Tools 读取同一份 [CMakePresets.json](../../CMakePresets.json)。

```sh
cmake --preset kernel
cmake --build --preset kernel --parallel 4
ctest --preset kernel
```

| 预设 | 构建目录 | 依赖 |
| --- | --- | --- |
| `kernel` | `.build/kernel` | oneTBB 2023.1.0，默认在 `.cache/third-party/onetbb` |
| `desktop` | `.build/desktop` | 另需下文的桌面依赖；SDL3 配置默认在 `.cache/third-party/sdl3/3.4.16/sdk/share/cmake/SDL3`，EnTT 默认在 `.cache/third-party/entt/3.15.0` |
| `hub` | `hub/.build` | 桌面依赖与仓库内的 `hub/Source`，发布和启动见 [Hub 指南](../hub/README.md) |

配置时可用 `-D` 覆盖本机路径，例如 `cmake --preset kernel -DTYE_ONETBB_SOURCE_DIR="$PWD/build/_deps/onetbb-src"`。旧构建目录包含绝对路径，调整源码布局后请在新目录重新配置。

## macOS 与 Windows 标准场景验证

仅需独立 CMake 3.22+、C++20、EnTT 3.15.0 和 SDL3 3.4.16。使用下文的 EnTT 输入和 SDL3 路径。Windows x64 使用对应 VC 包的 cmake 目录。可参考[双端工作流](../../.github/workflows/desktop-scene.yml)准备依赖。

```sh
cmake -S tests/external/DesktopScene -B .build/scene -DCMAKE_BUILD_TYPE=Release -DTYE_ENTT_INPUT_DIR=/path/to/entt-input -DSDL3_DIR=/path/to/SDL3/cmake
cmake --build .build/scene --config Release --parallel 4
ctest --test-dir .build/scene -C Release -V --no-tests=error
```

CTest 用 SDL dummy 驱动检查实体、输入和像素。在仓库根目录执行 `.build/scene/tye_desktop_scene templates/EmptyProject/Source/Assets` 打开可交互窗口。Visual Studio 生成器的程序路径为 `.build/scene/Release/tye_desktop_scene.exe`。左键拖动旋转视角，Esc 退出。加 `--check` 使用当前视频驱动自动检查并退出。程序只支持标准项目的立方体场景，完整引擎验证见[内核验证方案](../validation/KernelValidation.md)。

## macOS 桌面模块

完整构建还需要本地 Jolt 5.6.0、RmlUi 6.3 和 FreeType 2.13.3。首次准备依赖时运行以下命令。

```sh
python3 tools/build/prepare_jolt.py --download
python3 tools/build/prepare_rmlui.py --download
```

已有归档时，Jolt 脚本接受 `--archive` 参数。RmlUi 和 FreeType 的归档分别放在 `.cache/third-party/rmlui/6.3/source.tar.gz` 和 `.cache/third-party/freetype/2.13.3/source.tar.gz`，再运行 `python3 tools/build/prepare_rmlui.py`。

从对应的上游版本准备 SDL3 3.4.16 和 EnTT 3.15.0。`SDL3_DIR` 指向包含 SDL3 CMake 配置的目录。`TYE_ENTT_INPUT_DIR` 指向包含 `entt.hpp` 和 `LICENSE` 的目录，头文件取自 EnTT 的 `single_include/entt/entt.hpp`。保留上游文件字节，CMake 会校验哈希。[SDL3 发布版](https://github.com/libsdl-org/SDL/releases/tag/release-3.4.16) · [EnTT 发布版](https://github.com/skypjack/entt/releases/tag/v3.15.0)

将下列命令中的 `/path/to/` 路径换成实际位置。内核快速开始已经准备了命令中使用的 oneTBB 源码目录。

```sh
cmake -S . -B .build/desktop -DCMAKE_BUILD_TYPE=Debug \
  -DTYE_ONETBB_SOURCE_DIR="$PWD/.cache/third-party/onetbb" \
  -DTYE_BUILD_STAGE2_WINDOW_SDL3=ON \
  -DSDL3_DIR=/path/to/SDL3/cmake \
  -DTYE_BUILD_STAGE2_ECS=ON \
  -DTYE_ENTT_INPUT_DIR=/path/to/entt-input
cmake --build .build/desktop --target tye_host tye_editor tye_render \
  tye_project_sdk tye_package_bundles --parallel 4
```

项目运行使用自己的 `.tye/runtime.json` 和对应版本的模块。完整项目配置、资源包安装和模块暂存见[项目作者流程](../guides/EmptyProject/README.md)。

## 验证改动

使用 `python3 tools/build/check_kernel.py <build> --suite all` 构建并运行当前配置登记的全部测试。可改用 `--suite extended` 补跑内核以外的用例、`--suite faults` 检查故障恢复或 `--suite stress --rounds 3 --workers 3` 重复验证并发时序。`--inventory` 只查看清单。脚本生成 JUnit 报告需要 CTest 3.21 或更高版本。各组范围和证据位置见[内核验证方案](../validation/KernelValidation.md)。

在 macOS 已配置的开发构建目录上运行 `python3 tools/build/check_kernel.py <build> -j 5`，可一次构建并检查内核、模块生命周期、资源、项目构建与进程重启。脚本使用该目录缓存的 CMake 和 CTest。普通用例并行执行，耗时较长的代际切换和资源导入用例单独串行执行。缺少已启用的模块产物或测试入口会使检查失败。配置中未启用的可选模块仍检查源码边界，未生成的动态库不做二进制检查。

按改动构建所需测试目标，运行对应的 CTest 用例。`ctest --test-dir <build> -N` 可列出当前配置登记的用例。交互测试需要显示环境，并以 `-DTYE_TEST_INTERACTIVE=ON` 配置。SDK 修改还应验证从安装产物构建的独立消费者。具体测试入口和本地清理边界见[构建验证参考](../validation/KernelValidation.md)。
