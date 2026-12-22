"use strict";

const ShaderGraph = (() => {
    const types = Object.freeze({
        UV: { label: "屏幕 UV", inputs: [], output: "float2" },
        Sample: { label: "采样场景颜色", inputs: [["UV", "float2"]], output: "float4" },
        Grayscale: { label: "灰度", inputs: [["颜色", "float4"]], output: "float4" },
        Float: { label: "浮点数", inputs: [], output: "float", value: () => 1 },
        Color: { label: "常量颜色", inputs: [], output: "float4", value: () => [1, 1, 1, 1] },
        Parameter: { label: "Pass 参数", inputs: [], output: "float", value: () => 0 },
        Multiply: { label: "颜色乘系数", inputs: [["颜色", "float4"], ["系数", "float"]], output: "float4" },
        Mix: { label: "混合颜色", inputs: [["A", "float4"], ["B", "float4"], ["权重", "float"]], output: "float4" },
        Output: { label: "输出颜色", inputs: [["颜色", "float4"]], output: null },
    });

    const maxNodes = 128;
    const maxPosition = 4096;
    const maxFileBytes = 128 * 1024;
    const finiteFloat = (value) => typeof value === "number" && Number.isFinite(Math.fround(value));

    function validate(graph) {
        if (graph?.version !== 1 || !Array.isArray(graph.nodes) || graph.nodes.length > maxNodes) {
            throw new Error("无法读取节点图。请选择 v1 节点图，最多包含 128 个节点。");
        }

        const nodes = new Map();
        let output;
        for (const node of graph.nodes) {
            if (!node || !Number.isInteger(node.id) || node.id < 1 || node.id > 0x7fffffff ||
                !Object.hasOwn(types, node.type) || nodes.has(node.id)) {
                throw new Error("节点编号或类型无效。");
            }
            const schema = types[node.type];
            if (![node.x, node.y].every((n) => Number.isFinite(n) && n >= 0 && n <= maxPosition) ||
                !Array.isArray(node.inputs) || node.inputs.length !== schema.inputs.length) {
                throw new Error(`节点「${schema.label}」的位置或输入无效。`);
            }
            const { value } = node;
            if ((node.type === "Float" && !finiteFloat(value)) ||
                (node.type === "Parameter" && (!Number.isInteger(value) || value < 0 || value > 3)) ||
                (node.type === "Color" && (!Array.isArray(value) || value.length !== 4 ||
                    !value.every((v) => finiteFloat(v) && v >= 0 && v <= 1)))) {
                throw new Error(`节点「${schema.label}」的参数无效。`);
            }
            nodes.set(node.id, node);
            if (node.type === "Output") {
                if (output) throw new Error("节点图只能有一个输出颜色。");
                output = node;
            }
        }
        if (!output) throw new Error("节点图需要一个输出颜色。");

        for (const node of nodes.values()) {
            node.inputs.forEach((id, slot) => {
                if (id === null) return;
                const source = nodes.get(id);
                const [label, expected] = types[node.type].inputs[slot];
                if (!source || types[source.type].output !== expected) {
                    throw new Error(`「${types[node.type].label} / ${label}」需要 ${expected} 类型的输出。`);
                }
            });
        }

        const visiting = new Set();
        const visited = new Set();
        function visit(node) {
            if (visiting.has(node.id)) throw new Error("连线会形成循环依赖。");
            if (visited.has(node.id)) return;
            visiting.add(node.id);
            for (const input of node.inputs) if (input !== null) visit(nodes.get(input));
            visiting.delete(node.id);
            visited.add(node.id);
        }
        for (const node of nodes.values()) visit(node);
        return { nodes, output };
    }

    function literal(value) {
        const text = String(Math.fround(value));
        return /[.e]/.test(text) ? text : `${text}.0`;
    }

    function compile(graph) {
        const { nodes, output } = validate(graph);
        const lines = [];
        const emitted = new Set();
        function emit(id) {
            const node = nodes.get(id);
            const name = `node${id}`;
            if (emitted.has(id)) return name;
            const args = node.inputs.map((input, slot) => {
                if (input === null) {
                    const schema = types[node.type];
                    throw new Error(`请连接「${schema.label} / ${schema.inputs[slot][0]}」。`);
                }
                return emit(input);
            });
            let expression;
            switch (node.type) {
            case "UV": expression = "uv"; break;
            case "Sample": expression = `SourceColor.Sample(SourceSampler, ${args[0]})`; break;
            case "Grayscale":
                lines.push(`    float gray${id} = dot(${args[0]}.rgb, float3(0.2126, 0.7152, 0.0722));`);
                expression = `float4(gray${id}.xxx, ${args[0]}.a)`;
                break;
            case "Float": expression = literal(node.value); break;
            case "Color": expression = `float4(${node.value.map(literal).join(", ")})`; break;
            case "Parameter": expression = `Parameters.${"xyzw"[node.value]}`; break;
            case "Multiply": expression = `float4(${args[0]}.rgb * ${args[1]}, ${args[0]}.a)`; break;
            case "Mix": expression = `lerp(${args[0]}, ${args[1]}, saturate(${args[2]}))`; break;
            case "Output":
                lines.push(`    return ${args[0]};`);
                return name;
            }
            lines.push(`    ${types[node.type].output} ${name} = ${expression};`);
            emitted.add(id);
            return name;
        }
        emit(output.id);
        return [
            "Texture2D<float4> SourceColor : register(t0, space0);",
            "SamplerState SourceSampler : register(s0, space0);",
            "cbuffer PassParameters : register(b0, space0) {",
            "    float4 Parameters;",
            "};",
            "",
            "float4 MainPS(float2 uv : TEXCOORD0) : SV_Target0 {",
            ...lines,
            "}",
            "",
        ].join("\n");
    }

    function connect(graph, from, to, slot) {
        const { nodes } = validate(graph);
        const target = nodes.get(to);
        if (!target || !Number.isInteger(slot) || slot < 0 || slot >= target.inputs.length) {
            throw new Error("请选择有效的输入端口。");
        }
        const next = {
            version: 1,
            nodes: graph.nodes.map((node) => node.id === to
                ? { ...node, inputs: node.inputs.map((input, i) => i === slot ? from : input) }
                : node),
        };
        validate(next);
        return next;
    }

    function assetManifest(name) {
        if (typeof name !== "string" || !/^[\p{L}\p{N}_-]{1,64}$/u.test(name)) {
            throw new Error("文件名需要 1–64 个字，只能使用字母、数字、下划线或连字符。");
        }
        return JSON.stringify({
            version: 1,
            source: `${name}.hlsl`,
            entry: "MainPS",
            contract: "tye.render.fullscreen.v1",
        }, null, 2) + "\n";
    }

    function example() {
        return {
            version: 1,
            nodes: [
                { id: 1, type: "UV", x: 24, y: 124, inputs: [] },
                { id: 2, type: "Sample", x: 218, y: 92, inputs: [1] },
                { id: 3, type: "Grayscale", x: 412, y: 132, inputs: [2] },
                { id: 4, type: "Output", x: 606, y: 102, inputs: [3] },
            ],
        };
    }

    return { types, maxNodes, maxPosition, maxFileBytes, validate, compile, connect, assetManifest, example };
})();

if (typeof module !== "undefined" && module.exports) module.exports = ShaderGraph;
