# TYE Hub

Hub 负责发现、创建和打开 TYE 项目。公开仓只内置 templates/EmptyProject/，用于创建干净的项目骨架；项目源码、资源和本地构建目录由使用者自行维护。

## 构建与启动

在仓库根目录准备 oneTBB、SDL3、EnTT、Jolt、RmlUi 和 FreeType 后运行：

    cmake --preset hub
    cmake --build --preset hub --parallel 4
    python3 -B hub/tools/run_hub.py

hub/.build 是本机生成的构建目录，不提交到 Git。Hub 会从仓库根目录发现 templates/EmptyProject，也会发现与 Hub 同级、包含 .tye/project.json 和 .tye/runtime.json 的用户项目。

## 项目创建

空白项目复制自 templates/EmptyProject/。复制过程会生成新的项目身份，保留 Source/Assets、Source/Engine 和 .tye 中的公开配置，并排除构建产物、缓存、模块二进制和本机布局。

项目自己的 .tye/runtime.json 决定运行时配置；构建项目时使用对应的 CMake 配置和 SDK。公开仓不提供内部测试场景、角色模型或动画资产。

## 验证

    cmake --build hub/.build --target tye_hub_project_state_tests --parallel 4
    ctest --test-dir hub/.build -R '^tye_hub_project_state$' --output-on-failure
