"use strict";

const byId = (id) => document.getElementById(id);
const viewport = byId("viewport");
const board = byId("board");
const canvas = byId("wires");
const properties = byId("properties");
const statusElement = byId("status");
const dialog = byId("downloads");
const { types, maxNodes, maxPosition } = ShaderGraph;
const undoStack = [];
const redoStack = [];
const cards = new Map();
let graph = ShaderGraph.example();
let selected = 3;
let pendingOutput = null;
let shader = "";
let drag = null;
let wireFrame = 0;
let savedGraph = JSON.stringify(graph);
let openRevision = 0;

function say(message, error = false) {
    statusElement.textContent = message;
    statusElement.classList.toggle("error", error);
}

function button(label, action) {
    const control = document.createElement("button");
    control.type = "button";
    control.textContent = label;
    control.addEventListener("click", action);
    return control;
}

function field(label, control) {
    const wrapper = document.createElement("label");
    wrapper.append(label, control);
    properties.append(wrapper);
}

function remember(previous) {
    undoStack.push(structuredClone(previous));
    if (undoStack.length > 64) undoStack.shift();
    redoStack.length = 0;
}

function commit(next, message) {
    ShaderGraph.validate(next);
    remember(graph);
    graph = next;
    pendingOutput = null;
    render();
    if (shader) say(message);
}

function replay(from, to, message) {
    if (drag || !from.length) return;
    to.push(graph);
    graph = from.pop();
    pendingOutput = null;
    render();
    if (shader) say(message);
}

function updateButtons() {
    byId("undo").disabled = undoStack.length === 0;
    byId("redo").disabled = redoStack.length === 0;
    for (const control of byId("node-types").children) control.disabled = graph.nodes.length >= maxNodes;
    byId("count").textContent = `${graph.nodes.length} 个节点`;
}

function updateBoardSize() {
    const width = Math.max(viewport.clientWidth, ...graph.nodes.map((node) => node.x + 192));
    const height = Math.max(viewport.clientHeight, ...graph.nodes.map((node) => node.y + 170));
    board.style.width = `${width}px`;
    board.style.height = `${height}px`;
}

function queueWires() {
    if (wireFrame) return;
    wireFrame = requestAnimationFrame(() => {
        wireFrame = 0;
        const width = viewport.clientWidth;
        const height = viewport.clientHeight;
        const scale = window.devicePixelRatio || 1;
        const origin = viewport.getBoundingClientRect();
        canvas.style.width = `${width}px`;
        canvas.style.height = `${height}px`;
        canvas.width = Math.round(width * scale);
        canvas.height = Math.round(height * scale);
        const ctx = canvas.getContext("2d");
        if (!ctx) return;
        ctx.setTransform(scale, 0, 0, scale, 0, 0);
        ctx.lineWidth = 2;
        for (const node of graph.nodes) {
            node.inputs.forEach((input, index) => {
                if (input === null) return;
                const source = cards.get(input).output;
                const from = source.getBoundingClientRect();
                const to = cards.get(node.id).inputs[index].getBoundingClientRect();
                const x1 = from.right - origin.left;
                const y1 = from.top + from.height / 2 - origin.top;
                const x2 = to.left - origin.left;
                const y2 = to.top + to.height / 2 - origin.top;
                const bend = Math.max(26, Math.abs(x2 - x1) / 2);
                ctx.strokeStyle = getComputedStyle(source).getPropertyValue("--port-color").trim();
                ctx.beginPath();
                ctx.moveTo(x1, y1);
                ctx.bezierCurveTo(x1 + bend, y1, x2 - bend, y2, x2, y2);
                ctx.stroke();
            });
        }
    });
}

function refreshSelection() {
    for (const [id, card] of cards) {
        card.element.classList.toggle("selected", id === selected);
        card.title.setAttribute("aria-pressed", String(id === selected));
        card.output?.setAttribute("aria-pressed", String(id === pendingOutput));
    }
}

function select(id) {
    if (selected === id) return;
    selected = id;
    refreshSelection();
    renderProperties();
}

function inputClicked(node, slot) {
    select(node.id);
    if (pendingOutput === null) {
        say("先选择一个输出端口。");
        return;
    }
    try {
        if (node.inputs[slot] === pendingOutput) {
            pendingOutput = null;
            refreshSelection();
            say("这两个端口已经相连。");
            return;
        }
        commit(ShaderGraph.connect(graph, pendingOutput, node.id, slot), "已连接端口。");
    } catch (error) {
        say(error.message, true);
    }
}

function makePort(label, type, action) {
    const port = button(label, action);
    port.className = `port ${type}`;
    const typeLabel = document.createElement("small");
    typeLabel.textContent = type;
    port.append(typeLabel);
    return port;
}

function setPosition(node, card) {
    card.style.left = `${node.x}px`;
    card.style.top = `${node.y}px`;
}

function handleDrag(title, node, card) {
    title.addEventListener("pointerdown", (event) => {
        if (!event.isPrimary || event.button !== 0 || drag) return;
        title.setPointerCapture(event.pointerId);
        drag = { id: event.pointerId, x: event.clientX, y: event.clientY, node, previous: null };
    });
    title.addEventListener("pointermove", (event) => {
        if (drag?.id !== event.pointerId || drag.node !== node) return;
        const dx = event.clientX - drag.x;
        const dy = event.clientY - drag.y;
        if (!drag.previous) {
            if (Math.hypot(dx, dy) < 4) return;
            drag.previous = structuredClone(graph);
            drag.startX = node.x;
            drag.startY = node.y;
            select(node.id);
        }
        node.x = Math.min(maxPosition, Math.max(8, Math.round(drag.startX + dx)));
        node.y = Math.min(maxPosition, Math.max(8, Math.round(drag.startY + dy)));
        setPosition(node, card);
        updateBoardSize();
        queueWires();
    });
    function finish(event, cancel) {
        if (drag?.id !== event.pointerId || drag.node !== node) return;
        const previous = drag.previous;
        drag = null;
        if (!previous) return;
        if (cancel) {
            graph = previous;
            render();
        } else {
            remember(previous);
            updateButtons();
        }
    }
    title.addEventListener("pointerup", (event) => finish(event, false));
    title.addEventListener("lostpointercapture", (event) => finish(event, true));
}

function renderNodes() {
    const oldFocus = document.activeElement?.id;
    const fragment = document.createDocumentFragment();
    const used = new Set(graph.nodes.flatMap((node) => node.inputs));
    cards.clear();
    for (const node of graph.nodes) {
        const schema = types[node.type];
        const card = document.createElement("article");
        card.className = "node";
        setPosition(node, card);
        const title = button(schema.label, () => select(node.id));
        title.className = "node-title";
        title.id = `node-${node.id}`;
        handleDrag(title, node, card);
        card.append(title);
        const pins = document.createElement("div");
        pins.className = "ports";
        const inputs = schema.inputs.map(([label, type], slot) => {
            const port = makePort(label, type, () => inputClicked(node, slot));
            port.id = `node-${node.id}-input-${slot}`;
            port.setAttribute("aria-label", `${schema.label}，输入${label}，${type}`);
            if (node.inputs[slot] !== null) port.classList.add("connected");
            pins.append(port);
            return port;
        });
        let output;
        if (schema.output) {
            output = makePort("输出", schema.output, () => {
                select(node.id);
                pendingOutput = pendingOutput === node.id ? null : node.id;
                refreshSelection();
                say(pendingOutput === null ? "已取消连线。" : `已选「${schema.label}」的输出。请选择一个输入。`);
            });
            output.id = `node-${node.id}-output`;
            output.setAttribute("aria-label", `${schema.label}，输出${schema.output}`);
            output.classList.add("output");
            if (used.has(node.id)) output.classList.add("connected");
            pins.append(output);
        }
        card.append(pins);
        fragment.append(card);
        cards.set(node.id, { element: card, title, inputs, output });
    }
    board.replaceChildren(fragment);
    refreshSelection();
    if (oldFocus?.startsWith("node-")) byId(oldFocus)?.focus({ preventScroll: true });
    updateBoardSize();
    queueWires();
}

function updateValue(node, value) {
    try {
        commit({ version: 1, nodes: graph.nodes.map((other) => other.id === node.id
            ? { ...other, value } : other) }, "已更新节点参数。");
    } catch (error) {
        renderProperties();
        say(error.message, true);
    }
}

function renderProperties() {
    const node = graph.nodes.find((item) => item.id === selected);
    properties.replaceChildren();
    if (!node) {
        properties.textContent = "选择画布上的节点查看属性。";
        return;
    }
    const schema = types[node.type];
    const heading = document.createElement("h3");
    heading.textContent = schema.label;
    properties.append(heading);
    if (node.type === "Float") {
        const value = document.createElement("input");
        value.type = "number";
        value.step = "any";
        value.value = node.value;
        value.addEventListener("change", () => updateValue(node, value.valueAsNumber));
        field("数值", value);
    }
    if (node.type === "Color") {
        const color = document.createElement("input");
        color.type = "color";
        color.value = "#" + node.value.slice(0, 3)
            .map((v) => Math.round(v * 255).toString(16).padStart(2, "0")).join("");
        color.addEventListener("change", () => {
            const rgb = [1, 3, 5].map((i) => Number.parseInt(color.value.slice(i, i + 2), 16) / 255);
            updateValue(node, [...rgb, node.value[3]]);
        });
        field("颜色", color);
        const alpha = document.createElement("input");
        alpha.type = "number";
        alpha.min = 0;
        alpha.max = 1;
        alpha.step = 0.01;
        alpha.value = node.value[3];
        alpha.addEventListener("change", () => updateValue(node, [...node.value.slice(0, 3), alpha.valueAsNumber]));
        field("Alpha", alpha);
    }
    if (node.type === "Parameter") {
        const component = document.createElement("select");
        for (const [index, name] of Array.from("xyzw").entries()) component.add(new Option(name, index));
        component.value = node.value;
        component.addEventListener("change", () => updateValue(node, Number(component.value)));
        field("分量", component);
    }
    node.inputs.forEach((source, slot) => {
        if (source === null) return;
        properties.append(button(`断开${schema.inputs[slot][0]}`, () => {
            commit(ShaderGraph.connect(graph, null, node.id, slot), "已断开连接。");
        }));
    });
    if (node.type !== "Output") {
        properties.append(button("删除节点", () => {
            const nodes = graph.nodes.filter((other) => other !== node).map((other) => ({
                ...other, inputs: other.inputs.map((input) => input === node.id ? null : input),
            }));
            selected = null;
            commit({ version: 1, nodes }, "已删除节点。可以撤销。");
        }));
    }
}

function render() {
    updateButtons();
    renderNodes();
    renderProperties();
    try {
        shader = ShaderGraph.compile(graph);
        byId("hlsl").textContent = shader;
    } catch (error) {
        shader = "";
        byId("hlsl").textContent = error.message;
        say(error.message, true);
    }
}

for (const [type, schema] of Object.entries(types)) {
    if (type === "Output") continue;
    byId("node-types").append(button(schema.label, () => {
        // Find a free ID so deleting a node or reopening a graph remains safe.
        const ids = new Set(graph.nodes.map((node) => node.id));
        let id = 1;
        while (ids.has(id)) id++;
        const offset = ((id - 1) % 6) * 24;
        const node = {
            id, type,
            x: Math.min(maxPosition, viewport.scrollLeft + 30 + offset),
            y: Math.min(maxPosition, viewport.scrollTop + 30 + offset),
            inputs: schema.inputs.map(() => null),
        };
        if (schema.value) node.value = schema.value();
        selected = id;
        commit({ version: 1, nodes: [...graph.nodes, node] }, `已添加「${schema.label}」。`);
        cards.get(id).title.focus();
    }));
}

byId("undo").addEventListener("click", () => replay(undoStack, redoStack, "已撤销。"));
byId("redo").addEventListener("click", () => replay(redoStack, undoStack, "已重做。"));
viewport.addEventListener("scroll", queueWires);
new ResizeObserver(() => { updateBoardSize(); queueWires(); }).observe(viewport);

document.addEventListener("keydown", (event) => {
    if (event.key === "Escape" && pendingOutput !== null && !dialog.open) {
        pendingOutput = null;
        refreshSelection();
        say("已取消连线。");
    }
    if (!(event.metaKey || event.ctrlKey) || event.key.toLowerCase() !== "z" || dialog.open ||
        document.activeElement?.matches("input, textarea, select, [contenteditable]")) return;
    event.preventDefault();
    if (event.shiftKey) replay(redoStack, undoStack, "已重做。");
    else replay(undoStack, redoStack, "已撤销。");
});

const openFile = byId("open-file");
byId("open").addEventListener("click", () => openFile.click());
openFile.addEventListener("change", async () => {
    const file = openFile.files[0];
    openFile.value = "";
    if (!file) return;
    const revision = ++openRevision;
    const previous = JSON.stringify(graph);
    try {
        if (file.size > ShaderGraph.maxFileBytes) throw new Error("节点图文件超过 128 KiB。");
        const text = await file.text();
        if (revision !== openRevision) return;
        if (JSON.stringify(graph) !== previous) throw new Error("读取期间节点图已修改。请重新打开文件。");
        let loaded;
        try { loaded = JSON.parse(text); }
        catch { throw new Error("请选择有效的节点图 JSON 文件。"); }
        ShaderGraph.validate(loaded);
        selected = null;
        commit(loaded, "已打开节点图。");
        savedGraph = JSON.stringify(graph);
        const name = file.name.replace(/\.shadergraph\.json$/i, "");
        try {
            ShaderGraph.assetManifest(name);
            byId("asset-name").value = name;
        } catch { /* Keep the prior export name for files with unsupported names. */ }
    } catch (error) {
        if (revision === openRevision) say(error.message, true);
    }
});

function downloadLink(link, bytes, fileName) {
    if (link.href.startsWith("blob:")) URL.revokeObjectURL(link.href);
    link.href = URL.createObjectURL(new Blob([bytes], { type: "application/octet-stream" }));
    link.download = fileName;
}

byId("save").addEventListener("click", () => {
    const name = byId("asset-name").value;
    try { ShaderGraph.assetManifest(name); }
    catch (error) { say(error.message, true); return; }
    const text = JSON.stringify(graph, null, 2) + "\n";
    const link = document.createElement("a");
    downloadLink(link, text, `${name}.shadergraph.json`);
    link.click();
    setTimeout(() => URL.revokeObjectURL(link.href), 2000);
    savedGraph = JSON.stringify(graph);
    say("已请求保存节点图。");
});

byId("export").addEventListener("click", () => {
    const name = byId("asset-name").value;
    try {
        const manifest = ShaderGraph.assetManifest(name);
        shader = ShaderGraph.compile(graph);
        downloadLink(byId("download-hlsl"), shader, `${name}.hlsl`);
        downloadLink(byId("download-manifest"), manifest, `${name}.shader.json`);
        dialog.showModal();
    } catch (error) {
        say(error.message, true);
    }
});
window.addEventListener("beforeunload", (event) => {
    if (savedGraph !== JSON.stringify(graph)) event.preventDefault();
});

render();
