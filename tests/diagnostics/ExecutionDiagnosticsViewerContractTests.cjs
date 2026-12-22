const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

const root = path.resolve(__dirname, '../..');
const html = fs.readFileSync(path.join(root, 'tools/diagnostics/ExecutionDiagnosticsViewer.html'), 'utf8');
const script = html.match(/<script>([\s\S]*?)<\/script>/)?.[1];
assert.ok(script);
const setup = script.slice(0, script.indexOf("$('open').onclick"));
const context = vm.createContext({});
vm.runInContext(setup, context, {filename: 'ExecutionDiagnosticsViewer.html'});
const parse = document => vm.runInContext(`parseDocument(${JSON.stringify(JSON.stringify(document))})`, context);

const original = JSON.parse(fs.readFileSync(process.argv[2], 'utf8'));
const initial = parse(original);
assert.ok([...initial.graphs.values()].some(graph => graph.availability === 'available'));
const document = structuredClone(original);
const partition = document.executionDiagnostics.plans.flatMap(plan => plan.partitions)
    .find(part => part.graphs.some(graph => graph.availability === 'available'));
assert.ok(partition, 'real Host JSON must contain a captured graph');
partition.graphs.push(
    {graph: null, availability: 'unavailable', reason: 'diagnostic_identity_exhausted'},
    {graph: null, availability: 'unavailable', reason: 'diagnostic_budget_or_capacity'});
const parsed = parse(document);
const missing = [...parsed.graphs.entries()].filter(([, graph]) => graph.graph === null);
assert.equal(missing.length, 2);
assert.notEqual(missing[0][0], missing[1][0]);
const parsedPartition = parsed.plans.flatMap(plan => plan.partitions)
    .find(part => part.graphs.some(graph => graph.graph === null));
assert.equal(parsed.graphKeys.get(parsedPartition.graphs.at(-2)), missing[0][0]);
assert.equal(parsed.graphKeys.get(parsedPartition.graphs.at(-1)), missing[1][0]);
assert.deepEqual(missing.map(([, graph]) => graph.reason),
    ['diagnostic_identity_exhausted', 'diagnostic_budget_or_capacity']);

const badGraph = structuredClone(document);
badGraph.executionDiagnostics.plans.flatMap(plan => plan.partitions)
    .find(part => part.graphs.some(graph => graph.availability === 'available'))
    .graphs.find(graph => graph.availability === 'available').graph = null;
assert.throws(() => parse(badGraph), /graph/);
const badReason = structuredClone(document);
badReason.executionDiagnostics.plans.flatMap(plan => plan.partitions)
    .find(part => part.graphs.some(graph => graph.graph === null))
    .graphs.find(graph => graph.graph === null).reason = '';
assert.throws(() => parse(badReason), /reason/);
const badMapping = structuredClone(original);
const mapped = badMapping.executionDiagnostics.plans.flatMap(plan => plan.partitions)
    .flatMap(part => part.graphs).find(graph => graph.commandMapping?.some(mapping => mapping.dispatch === 'named_location_queue'));
assert.ok(mapped);
mapped.commandMapping.find(mapping => mapping.dispatch === 'named_location_queue').dispatchNode = null;
assert.throws(() => parse(badMapping), /dispatchNode/);
const badNode = structuredClone(original);
badNode.executionDiagnostics.plans.flatMap(plan => plan.partitions)
    .flatMap(part => part.graphs).find(graph => graph.availability === 'available' && graph.nodes.length)
    .nodes[0].id = null;
assert.throws(() => parse(badNode), /node.id/);

const many = structuredClone(original);
const manyPartition = many.executionDiagnostics.plans.flatMap(plan => plan.partitions)
    .find(part => part.graphs.some(graph => graph.commandMapping?.some(mapping => mapping.dispatch === 'named_location_queue')));
const originalGraph = manyPartition.graphs.find(graph =>
    graph.commandMapping?.some(mapping => mapping.dispatch === 'named_location_queue'));
const largeGraph = structuredClone(originalGraph);
const allGraphIds = many.executionDiagnostics.plans.flatMap(plan => plan.partitions)
    .flatMap(part => part.graphs).concat(many.executionDiagnostics.trace.graphs ?? [])
    .filter(graph => graph.graph !== null).map(graph => BigInt(graph.graph));
largeGraph.graph = String(allGraphIds.reduce((maximum, id) => id > maximum ? id : maximum, 0n) + 1n);
const template = largeGraph.commandMapping.find(mapping => mapping.dispatch === 'named_location_queue');
const command = largeGraph.nodes.find(node => node.id === template.commandNode);
const ready = largeGraph.nodes.find(node => node.id === template.backendInput);
let nextNodeId = largeGraph.nodes.reduce((maximum, node) =>
    BigInt(node.id) > maximum ? BigInt(node.id) : maximum, 0n) + 1n;
for (let i = 0; i < 512; ++i) {
    const commandNode = String(nextNodeId++);
    const readyNode = String(nextNodeId++);
    largeGraph.nodes.push({...command, id: commandNode}, {...ready, id: readyNode});
    largeGraph.commandMapping.push({...template, commandNode, backendInput: readyNode});
}
manyPartition.graphs.push(largeGraph);
const manyParsed = parse(many);
assert.equal(manyParsed.graphs.get(largeGraph.graph).commandMapping.length,
    originalGraph.commandMapping.length + 512);
largeGraph.commandMapping.at(-1).backendInput = largeGraph.commandMapping.at(-1).commandNode;
assert.throws(() => parse(many), /节点类型不匹配/);

console.log('Viewer parsed real Host JSON, retained two null-ID records, and validated 512 additional mappings.');
