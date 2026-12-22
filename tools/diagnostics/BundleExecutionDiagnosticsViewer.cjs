// Package an existing Host export with the offline viewer, without changing it.
const fs = require('node:fs');
const path = require('node:path');

const [input, output] = process.argv.slice(2);
if (!input || !output || process.argv.length !== 4) {
    throw new Error('Usage: node BundleExecutionDiagnosticsViewer.cjs INPUT.json OUTPUT.html');
}
const bytes = fs.readFileSync(input);
if (bytes.length > 64 * 1024 * 1024) throw new Error('Export exceeds viewer limit');
JSON.parse(bytes.toString('utf8'));
const viewer = fs.readFileSync(path.join(__dirname, 'ExecutionDiagnosticsViewer.html'), 'utf8');
const filename = Buffer.from(path.basename(input), 'utf8').toString('base64');
const preload = `
<script id="embedded-host-export" type="application/octet-stream">${bytes.toString('base64')}</script>
<script>
(async () => {
    const decode = text => Uint8Array.from(atob(text), c => c.charCodeAt(0));
    const bytes = decode(document.getElementById('embedded-host-export').textContent.trim());
    const filename = new TextDecoder().decode(decode('${filename}'));
    await loadFile(new File([bytes], filename, {type: 'application/json'}));
    if (!model || !$('error').hidden) return;
    const candidates = [...model.graphs.entries()].filter(([, g]) => g.availability === 'available');
    candidates.sort((a, b) => b[1].commandMapping.length - a[1].commandMapping.length);
    if (candidates.length) {
        $('graph').value = candidates[0][0];
        selectGraph();
    }
})();
</script>
`;
if (!viewer.includes('</body>')) throw new Error('Viewer document has no body terminator');
fs.writeFileSync(output, viewer.replace('</body>', preload + '</body>'), {flag: 'wx'});
console.log(path.resolve(output));
