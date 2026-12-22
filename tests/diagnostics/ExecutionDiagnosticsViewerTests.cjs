// Offline browser checks. Use an already-installed Playwright and browser; never install here.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const {pathToFileURL} = require('node:url');
const {chromium} = require('playwright');

async function main() {
    const root = path.resolve(__dirname, '../..');
    const fixtures = path.resolve(process.env.TYE_VIEWER_FIXTURES || path.join(root, 'build-async-normal'));
    const output = process.env.TYE_VIEWER_SCREENSHOT;
    const browser = await chromium.launch({headless: true,
        ...(process.env.TYE_VIEWER_BROWSER ? {executablePath: process.env.TYE_VIEWER_BROWSER} : {})});
    try {
        const page = await browser.newPage({viewport: {width: 1440, height: 1050}});
        const errors = [], remote = [];
        page.on('pageerror', e => errors.push(String(e)));
        page.on('request', r => {if (/^https?:/.test(r.url())) remote.push(r.url());});
        await page.goto(pathToFileURL(path.join(root, 'tools/diagnostics/ExecutionDiagnosticsViewer.html')).href);
        const load = async name => {
            await page.locator('#file').setInputFiles(path.join(fixtures, name));
            await page.waitForFunction(name => document.getElementById('filename').textContent === name,
                path.basename(name));
            assert.equal(await page.locator('#error').isVisible(), false);
        };
        await load('async-execution-trace-parallel.json');
        assert.ok(await page.locator('#graph-canvas .node').count() >= 4);
        await page.locator('#graph-canvas .node').first().click();
        assert.match(await page.locator('#detail').textContent(), /commandMapping/);
        await page.locator('#layer').selectOption('backend');
        assert.ok(await page.locator('#graph-canvas .node').count() >= 6);
        await page.locator('#layer').selectOption('logical');
        const [download] = await Promise.all([
            page.waitForEvent('download'), page.locator('#export-svg').click()
        ]);
        const downloaded = fs.readFileSync(await download.path(), 'utf8');
        assert.match(downloaded, /<svg/);
        assert.match(downloaded, /stroke=/);
        await page.locator('#tab-trace').click();
        assert.ok(await page.locator('#timeline .bar').count() > 0);
        await page.locator('#epoch').selectOption('none');
        assert.ok(await page.locator('#events tbody tr').count() > 0);
        assert.equal(await page.locator('#timeline .bar').count(), 0);
        await page.locator('#epoch').selectOption('all');
        await page.locator('#kind').selectOption('callback_begin');
        assert.ok((await page.locator('#events tbody tr').allTextContents()).every(x=>x.includes('callback_begin')));
        await page.locator('#events tbody button').first().click();
        assert.match(await page.locator('#event-detail').textContent(), /nanoseconds/);
        await page.locator('#tab-trigger').click();
        assert.equal(await page.locator('#occurrences .trigger-card').count(), 2);
        await page.locator('#occurrences button').first().click();
        assert.match(await page.locator('#trigger-events').textContent(), /trigger_armed/);
        await page.locator('#trigger-events tbody button').first().click();
        assert.match(await page.locator('#trigger-detail').textContent(), /samplePhase/);
        await page.locator('#tab-graph').click();
        if (output) await page.screenshot({path: output, fullPage: true});

        await load('async-execution-trace-strict.json');
        await page.locator('#layer').selectOption('strict');
        assert.equal(await page.locator('#graph-canvas .node').count(), 3);
        assert.match(await page.locator('#graph-note').textContent(), /不是新 DAG 依赖/);
        await load('Testing/Tmp/execution-diagnostic-exact.json');
        await page.locator('#layer').selectOption('logical');
        await page.locator('#graph-canvas .node.command').first().click();
        assert.match(await page.locator('#detail').textContent(), /9007199254741009/);
        await page.locator('#plan').selectOption('0');
        assert.match(await page.locator('#plan-info').textContent(), /not_compiled/);
        assert.equal(await page.locator('#graph-canvas svg').count(), 0);

        await load('Testing/Tmp/f3-real-module-diagnostic.json');
        assert.match(await page.locator('#health').textContent(), /不完整/);
        const retireIndex = await page.evaluate(() => model.plans.findIndex(p =>
            p.partitions.some(x=>x.retiredInPublication === true) &&
            p.partitions.some(x=>x.retiredInPublication === false)));
        assert.ok(retireIndex >= 0);
        await page.locator('#plan').selectOption(String(retireIndex));
        assert.match(await page.locator('#plan-info').textContent(), /共享/);

        for (const variant of ['disabled', 'overflow']) {
            await load(`Testing/Tmp/execution-diagnostic-exact-${variant}.json`);
            assert.match(await page.locator('#health').textContent(), /不完整/);
            if (variant === 'disabled') {
                await page.locator('#tab-trace').click();
                assert.match(await page.locator('#trace-info').textContent(), /disabled/);
                assert.equal(await page.locator('#timeline svg').count(), 0);
            }
        }
        // Version/type rejection preserves the previous valid document.
        const base = JSON.parse(fs.readFileSync(path.join(fixtures, 'async-execution-trace-parallel.json')));
        // Keep the real Host envelope; only the rare identity-exhaustion graph
        // records are contract fixtures, not a claimed production occurrence.
        const unavailable = JSON.parse(fs.readFileSync(path.join(fixtures,
            'Testing/Tmp/f3-real-module-diagnostic.json'), 'utf8'));
        const planWithGraph = unavailable.executionDiagnostics.plans.find(p =>
            p.partitions.some(part => part.graphs.length));
        assert.ok(planWithGraph);
        const partition = planWithGraph.partitions.find(part => part.graphs.length);
        partition.graphs.push(
            {graph:null,availability:'unavailable',reason:'diagnostic_identity_exhausted'},
            {graph:null,availability:'unavailable',reason:'diagnostic_budget_or_capacity'});
        await page.locator('#file').setInputFiles({name:'unavailable-graphs.json',mimeType:'application/json',buffer:Buffer.from(JSON.stringify(unavailable))});
        await page.waitForFunction(() => document.getElementById('filename').textContent === 'unavailable-graphs.json');
        assert.equal(await page.evaluate(() => [...model.graphs.values()].filter(g=>g.graph===null).length), 2);
        const unavailablePlan = unavailable.executionDiagnostics.plans.indexOf(planWithGraph);
        await page.locator('#tab-graph').click();
        await page.locator('#plan').selectOption(String(unavailablePlan));
        const nullOptions = await page.locator('#graph option').filter({hasText:'未分配 ID'}).count();
        assert.equal(nullOptions, 2);
        for (const reason of ['diagnostic_identity_exhausted','diagnostic_budget_or_capacity']) {
            const option = page.locator('#graph option').filter({hasText:reason});
            await page.locator('#graph').selectOption(await option.getAttribute('value'));
            assert.match(await page.locator('#graph-note').textContent(), new RegExp(reason));
        }
        const unavailableKey = await page.evaluate(() => [...model.graphs.keys()].find(k=>String(k).startsWith('unavailable:')));
        assert.equal(await page.locator('#trace-graph option[value="'+unavailableKey+'"]').count(), 0);
        const invalidGraph = structuredClone(unavailable);
        const bad = invalidGraph.executionDiagnostics.plans[unavailablePlan].partitions.find(part=>part.graphs.length).graphs[0];
        bad.graph = null;
        await page.locator('#file').setInputFiles({name:'available-null.json',mimeType:'application/json',buffer:Buffer.from(JSON.stringify(invalidGraph))});
        await page.waitForFunction(() => document.getElementById('error').textContent.includes('graph'));
        assert.notEqual(await page.locator('#filename').textContent(), 'available-null.json');

        const invalid = structuredClone(base); invalid.executionDiagnostics.formatVersion = 2;
        await page.locator('#file').setInputFiles({name:'unsupported.json',mimeType:'application/json',buffer:Buffer.from(JSON.stringify(invalid))});
        await page.locator('#error').waitFor({state:'visible'});
        assert.match(await page.locator('#error').textContent(), /formatVersion/);
        const unsafe = structuredClone(base); unsafe.executionDiagnostics.trace.events[0].executionSet = 9007199254741009;
        await page.locator('#file').setInputFiles({name:'unsafe.json',mimeType:'application/json',buffer:Buffer.from(JSON.stringify(unsafe))});
        await page.waitForFunction(() => document.getElementById('error').textContent.includes('十进制字符串'));
        assert.notEqual(await page.locator('#filename').textContent(), 'unsafe.json');

        // Partial and duplicate callback endpoints must not fabricate durations.
        const partial = structuredClone(base);
        partial.executionDiagnostics.trace.events = partial.executionDiagnostics.trace.events.filter(e=>e.kind!=='callback_end');
        await page.locator('#file').setInputFiles({name:'partial.json',mimeType:'application/json',buffer:Buffer.from(JSON.stringify(partial))});
        await page.waitForFunction(() => document.getElementById('filename').textContent === 'partial.json');
        await page.locator('#tab-trace').click();
        assert.equal(await page.locator('#timeline .bar').count(), 0);
        assert.match(await page.locator('#health').textContent(), /字段矛盾/);
        const duplicate = structuredClone(base);
        const begin = duplicate.executionDiagnostics.trace.events.find(e=>e.kind==='callback_begin');
        duplicate.executionDiagnostics.trace.events.push({...begin, sequence:'65536'});
        await page.locator('#file').setInputFiles({name:'duplicate-endpoint.json',mimeType:'application/json',buffer:Buffer.from(JSON.stringify(duplicate))});
        await page.waitForFunction(() => document.getElementById('filename').textContent === 'duplicate-endpoint.json');
        const expectedBars = base.executionDiagnostics.trace.events.filter(e=>e.kind==='callback_begin').length - 1;
        assert.equal(await page.locator('#timeline .bar').count(), expectedBars);

        const largeTime = structuredClone(base);
        const offset = 9007199254741009n;
        for(const e of largeTime.executionDiagnostics.trace.events) e.nanoseconds = (BigInt(e.nanoseconds)+offset).toString();
        largeTime.executionDiagnostics.trace.captureNanoseconds = (BigInt(largeTime.executionDiagnostics.trace.captureNanoseconds)+offset).toString();
        await page.locator('#file').setInputFiles({name:'large-clock.json',mimeType:'application/json',buffer:Buffer.from(JSON.stringify(largeTime))});
        await page.waitForFunction(() => document.getElementById('filename').textContent === 'large-clock.json');
        await page.locator('#timeline .bar').first().click();
        const pair = JSON.parse(await page.locator('#event-detail').textContent());
        assert.equal(pair.callbackDurationNanoseconds, (BigInt(pair.end.nanoseconds)-BigInt(pair.begin.nanoseconds)).toString());
        assert.equal(await page.locator('#timeline svg').getAttribute('width'), '1120');
        await load('async-execution-trace-parallel.json');
        await page.setViewportSize({width:390,height:844});
        await page.locator('#tab-graph').click();
        assert.equal(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth), true);
        assert.deepEqual(errors, []);
        assert.deepEqual(remote, []);
        console.log('PASS: real parallel/strict/retired/disabled/overflow JSON; uint64; fail-closed versions; pairing; offline; mobile; SVG export.');
    } finally { await browser.close(); }
}
main().catch(e=>{console.error(e);process.exitCode=1;});
