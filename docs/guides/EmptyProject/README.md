# EmptyProject

EmptyProject 是公开的空白项目模板。它包含一个最小 World、基础材质、默认渲染管线和项目侧模块源码，不包含角色、动画、内部测试场景或外部模型。

## 复制模板

Hub 会自动发现仓库内的 templates/EmptyProject。也可以直接复制模板目录，然后为新项目生成自己的 .tye/project.json 和 .tye/runtime.json。

## 独立构建

    cmake -S templates/EmptyProject/Source/Engine/Build -B templates/EmptyProject/.tye/Build/Project -DTyeProjectSdk_DIR=$PWD/hub/.build/project-sdk
    cmake --build templates/EmptyProject/.tye/Build/Project --parallel 4

项目资源位于 Source/Assets，项目模块位于 Source/Engine。构建缓存和本机模块暂存目录由 .gitignore 排除。
