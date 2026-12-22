# Infernux 光照与天空源码声明

本目录 SceneShaders.hpp 的程序化天空、GGX/Smith/Schlick、Burley 漫反射、
Karis BRDF 近似和局部光衰减公式参考并适配自 Infernux v0.4.0：
固定提交 dce69593f7c4fd98f112d1c1c35b05b70f9da2d0。

- cpp/infernux/function/scene/SceneEnvironment.h
- cpp/infernux/function/scene/LightingData.h
- cpp/infernux/function/renderer/lighting/CanonicalLightGpuBuffer.h
- python/Infernux/resources/shaders/skybox_procedural.frag
- python/Infernux/resources/shaders/math.glsl（skyGradient）
- python/Infernux/resources/shaders/pbr.glsl
- python/Infernux/resources/shaders/pbr.shadingmodel

上游：[Infernux](https://github.com/ChenlizheMe/Infernux/tree/v0.4.0)。
TYE 使用 SDL3/Metal 和自己的模块契约，没有引入上游 Python 执行体系。
定向光阴影与 GPU 执行图为 TYE 本轮自行实现，并非上游阴影代码移植。
没有移植上游聚簇光照、面积光、完整环境探针或 HDR 后处理链。

## 保留上游许可

MIT License

Copyright (c) 2024-2026 Lizhe Chen

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
