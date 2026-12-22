"use strict";

const test = require("node:test");
const assert = require("node:assert/strict");
const graph = require("./graph.js");

test("example generates the fullscreen v1 asset pair after a graph round trip", () => {
    const source = graph.compile(graph.example());
    assert.equal(graph.compile(JSON.parse(JSON.stringify(graph.example()))), source);
    for (const declaration of [
        "Texture2D<float4> SourceColor : register(t0, space0);",
        "SamplerState SourceSampler : register(s0, space0);",
        "cbuffer PassParameters : register(b0, space0)",
        "float4 MainPS(float2 uv : TEXCOORD0) : SV_Target0",
    ]) {
        assert.ok(source.includes(declaration), declaration);
    }
    assert.match(source, /node2 = SourceColor\.Sample\(SourceSampler, node1\)/);
    assert.match(source, /gray3 = dot\(node2\.rgb/);
    assert.match(source, /return node3;/);
    assert.deepEqual(JSON.parse(graph.assetManifest("Gray")), {
        version: 1, source: "Gray.hlsl", entry: "MainPS", contract: "tye.render.fullscreen.v1",
    });
    assert.throws(() => graph.assetManifest("../Gray"), /文件名/);
});

test("changed connections control the shader and disconnected inputs block export", () => {
    const start = graph.example();
    const bypass = graph.connect(start, 2, 4, 0);
    assert.doesNotMatch(graph.compile(bypass), /dot\(/);
    assert.match(graph.compile(start), /dot\(/);
    const cut = graph.connect(bypass, null, 4, 0);
    assert.doesNotThrow(() => graph.validate(cut));
    assert.throws(() => graph.compile(cut), /请连接.*输出颜色/);
    assert.match(graph.compile(graph.connect(cut, 3, 4, 0)), /return node3/);
});

test("type mismatches and cycles preserve the original graph", () => {
    const start = graph.example();
    const initial = JSON.stringify(start);
    assert.throws(() => graph.connect(start, 1, 4, 0), /需要 float4/);
    assert.throws(() => graph.connect(start, 3, 3, 0), /循环依赖/);
    assert.equal(JSON.stringify(start), initial);
});

test("a Pass parameter compiles to the selected component through a typed link", () => {
    const start = graph.example();
    start.nodes.push(
        { id: 5, type: "Parameter", x: 30, y: 240, inputs: [], value: 2 },
        { id: 6, type: "Multiply", x: 300, y: 240, inputs: [2, 5] },
    );
    const source = graph.compile(graph.connect(start, 6, 4, 0));
    assert.match(source, /node5 = Parameters\.z;/);
    assert.match(source, /float4\(node2\.rgb \* node5, node2\.a\)/);
});
