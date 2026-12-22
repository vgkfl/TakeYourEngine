// Offline viewport regressions using the real 100-character crowd export.
// Use an installed Playwright/browser; this test never downloads dependencies.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const {pathToFileURL} = require('node:url');
const {chromium} = require('playwright');

async function main() {
    const root = path.resolve(__dirname, '../..');
    const fixture = path.join(root, 'docs/assets/dag-20260927/current-crowd-dag.json');
    const preloaded = process.env.TYE_VIEWER_PRELOADED;
    const browser = await chromium.launch({headless: true,
        ...(process.env.TYE_VIEWER_BROWSER ? {executablePath: process.env.TYE_VIEWER_BROWSER} : {})});
    try {
        const page = await browser.newPage({viewport: {width: 1440, height: 1050}});
        const screenshot = async suffix => {
            const output = process.env.TYE_VIEWER_VIEWPORT_SCREENSHOT;
            if (!output) return;
            const parsed = path.parse(output);
            await page.screenshot({path: path.join(parsed.dir,
                `${parsed.name}${suffix}${parsed.ext || '.png'}`), fullPage: true});
        };
        const errors = [], remote = [];
        page.on('pageerror', error => errors.push(String(error)));
        page.on('request', request => {
            if (/^https?:/.test(request.url())) remote.push(request.url());
        });
        await page.goto(pathToFileURL(preloaded || path.join(root, 'tools/diagnostics/ExecutionDiagnosticsViewer.html')).href);
        if (!preloaded) await page.locator('#file').setInputFiles(fixture);
        await page.waitForFunction(name => document.getElementById('filename').textContent === name,
            path.basename(fixture));
        assert.equal(await page.locator('#error').isVisible(), false);

        const world = await page.evaluate(() => [...model.graphs.entries()].find(([, value]) =>
            value.nodes?.some(node => node.name === 'Stage2.Playable.CrowdPose.0'))?.[0]);
        assert.ok(world, 'the real export must contain the crowd World graph');
        if (preloaded) {
            assert.equal(await page.locator('#graph').inputValue(), world,
                'the preloaded viewer must initially select the crowd graph');
        } else {
            await page.locator('#graph').selectOption(world);
        }
        const canvas = page.locator('#graph-canvas');
        const nodes = canvas.locator('.node');
        const present = canvas.locator('.node[aria-label^="WindowSDL3.Present,"]');
        const zoomLabel = () => page.locator('#zoom-label').textContent();
        const fit = async expectedCount => {
            await page.waitForFunction(allowEmpty => {
                const wrap = document.getElementById('graph-canvas');
                const bounds = wrap.getBoundingClientRect();
                const left = bounds.left + wrap.clientLeft, top = bounds.top + wrap.clientTop;
                const nodes = [...wrap.querySelectorAll('.node')];
                return wrap.querySelector('svg') !== null && (nodes.length > 0 || allowEmpty) && nodes.every(node => {
                    const box = node.getBoundingClientRect();
                    return box.left >= left - 2 && box.top >= top - 2 &&
                        box.right <= left + wrap.clientWidth + 2 &&
                        box.bottom <= top + wrap.clientHeight + 2;
                });
            }, expectedCount === 0);
            if (expectedCount !== undefined) assert.equal(await nodes.count(), expectedCount);
            assert.equal(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth), true,
                'graph fitting must not create horizontal document overflow');
        };
        const visible = async locator => locator.evaluate(node => {
            const wrap = document.getElementById('graph-canvas');
            const bounds = wrap.getBoundingClientRect(), box = node.getBoundingClientRect();
            const left = bounds.left + wrap.clientLeft, top = bounds.top + wrap.clientTop;
            return box.left >= left && box.right <= left + wrap.clientWidth &&
                box.top >= top && box.bottom <= top + wrap.clientHeight;
        });
        const presentGeometry = async () => present.evaluate(node => {
            const wrap = document.getElementById('graph-canvas');
            const bounds = wrap.getBoundingClientRect(), box = node.getBoundingClientRect();
            const left = bounds.left + wrap.clientLeft, top = bounds.top + wrap.clientTop;
            return {
                viewport: {left, top, right: left + wrap.clientWidth, bottom: top + wrap.clientHeight},
                screen: {width: innerWidth, height: innerHeight},
                node: {left: box.left, top: box.top, right: box.right, bottom: box.bottom},
                viewBox: wrap.querySelector('svg').getAttribute('viewBox'),
                zoom: document.getElementById('zoom-label').textContent
            };
        });
        const transform = async () => canvas.evaluate(wrap => {
            const matrix = wrap.querySelector('svg').getScreenCTM();
            return {a: matrix.a, d: matrix.d, e: matrix.e, f: matrix.f};
        });
        const assertTranslation = (before, after, dx, dy, message) => {
            assert.ok(Math.abs(after.a - before.a) < .00001 && Math.abs(after.d - before.d) < .00001,
                `${message}: pan must preserve scale`);
            assert.ok(Math.abs(after.e - before.e - dx) < 2 && Math.abs(after.f - before.f - dy) < 2,
                `${message}: ${JSON.stringify({before, after, dx, dy})}`);
        };
        const blankPoint = async (dx, dy) => {
            await canvas.scrollIntoViewIfNeeded();
            const point = await canvas.evaluate((wrap, {dx, dy}) => {
                const box = wrap.getBoundingClientRect();
                const left = Math.max(box.left + wrap.clientLeft, 0) + 12;
                const top = Math.max(box.top + wrap.clientTop, 0) + 12;
                const right = Math.min(box.left + wrap.clientLeft + wrap.clientWidth, innerWidth) - 12;
                const bottom = Math.min(box.top + wrap.clientTop + wrap.clientHeight, innerHeight) - 12;
                const minX = left + Math.max(0, -dx), maxX = right - Math.max(0, dx);
                const minY = top + Math.max(0, -dy), maxY = bottom - Math.max(0, dy);
                if (minX > maxX || minY > maxY) return null;
                const fractions = [.5, .2, .8, 0, 1, .1, .9, .3, .7, .4, .6];
                for (const fy of fractions) for (const fx of fractions) {
                    const x = minX + (maxX - minX) * fx, y = minY + (maxY - minY) * fy;
                    const hit = document.elementFromPoint(x, y);
                    if (hit && wrap.contains(hit) && !hit.closest('.node, .edge')) return {x, y};
                }
                return null;
            }, {dx, dy});
            assert.ok(point, `an actual blank drag start must exist for ${dx}, ${dy}`);
            return point;
        };
        const drag = async (start, dx, dy, button = 'left') => {
            await page.mouse.move(start.x, start.y);
            await page.mouse.down({button});
            await page.mouse.move(start.x + dx, start.y + dy, {steps: 12});
            await page.mouse.up({button});
        };
        const zoomIn = async () => {
            for (let i = 0; i < 4; ++i) await page.locator('#zoom-in').click();
            await canvas.scrollIntoViewIfNeeded();
        };
        const exportMetadata = async () => {
            const [download] = await Promise.all([
                page.waitForEvent('download'), page.locator('#export-svg').click()
            ]);
            const text = fs.readFileSync(await download.path(), 'utf8');
            return page.evaluate(text => {
                const document = new DOMParser().parseFromString(text, 'image/svg+xml');
                const root = document.documentElement;
                return {parseErrors: document.querySelectorAll('parsererror').length,
                    viewBox: root.getAttribute('viewBox').trim().split(/\s+/).map(Number),
                    width: Number(root.getAttribute('width')), height: Number(root.getAttribute('height')),
                    nodeCount: document.querySelectorAll('.node').length};
            }, text);
        };

        await fit(22);
        assert.equal(await visible(present), true, 'the initial fit must include the far-right Present node');
        await screenshot('');
        const exportedFit = await exportMetadata();
        const originalBounds = await canvas.locator('svg').evaluate(svg => {
            const box = svg.getBBox();
            return {left: box.x, top: box.y, right: box.x + box.width, bottom: box.y + box.height};
        });
        assert.equal(exportedFit.parseErrors, 0);
        assert.equal(exportedFit.nodeCount, 22);
        assert.deepEqual(exportedFit.viewBox.slice(0, 2), [0, 0]);
        assert.ok(originalBounds.left >= 0 && originalBounds.top >= 0 &&
            originalBounds.right <= exportedFit.viewBox[2] && originalBounds.bottom <= exportedFit.viewBox[3],
            'export must include every original node and edge');
        assert.equal(exportedFit.width, exportedFit.viewBox[2]);
        assert.equal(exportedFit.height, exportedFit.viewBox[3]);

        // Fit has no overflow, but blank-space dragging must still move freely.
        const freeStart = await blankPoint(80, 60);
        const beforeFreePan = await transform();
        const beforeFreeNode = await nodes.first().boundingBox();
        await drag(freeStart, 80, 60);
        assertTranslation(beforeFreePan, await transform(), 80, 60, 'fit-state right/down drag');
        const afterFreeNode = await nodes.first().boundingBox();
        assert.ok(Math.abs(afterFreeNode.x - beforeFreeNode.x - 80) < 2 &&
            Math.abs(afterFreeNode.y - beforeFreeNode.y - 60) < 2,
            'node screen bounds must move even without overflowing content');
        await page.locator('#fit').click();
        await fit(22);

        const rightStart = await blankPoint(60, 30);
        const beforeRightDrag = await transform();
        await drag(rightStart, 60, 30, 'right');
        assertTranslation(beforeRightDrag, await transform(), 0, 0, 'right-button drag');
        await page.keyboard.press('Escape');

        // A node remains an interactive target, not a pan handle.
        const first = nodes.first(), second = nodes.nth(1), third = nodes.nth(2);
        await first.click();
        const firstDetail = await page.locator('#detail').textContent();
        assert.ok(await first.evaluate(node => node.classList.contains('selected')));
        await canvas.scrollIntoViewIfNeeded();
        const nodeBox = await first.boundingBox();
        const beforeNodeDrag = await transform();
        await drag({x: nodeBox.x + nodeBox.width / 2, y: nodeBox.y + nodeBox.height / 2}, 80, 40);
        assertTranslation(beforeNodeDrag, await transform(), 0, 0, 'node drag');
        await second.focus();
        await page.keyboard.press('Enter');
        assert.ok(await second.evaluate(node => node.classList.contains('selected')));
        assert.notEqual(await page.locator('#detail').textContent(), firstDetail);
        await third.focus();
        await page.keyboard.press('Space');
        assert.ok(await third.evaluate(node => node.classList.contains('selected')));

        const initialZoom = await zoomLabel();
        await zoomIn();
        assert.notEqual(await zoomLabel(), initialZoom);
        assert.equal(await visible(present), false, 'zoom should exercise an actually off-screen right edge');
        const panGeometry = [];
        for (let attempt = 0; attempt < 20 && !await visible(present); ++attempt) {
            await canvas.scrollIntoViewIfNeeded();
            const geometry = await presentGeometry();
            panGeometry.push(geometry);
            const view = geometry.viewport, node = geometry.node;
            const width = Math.min(view.right, geometry.screen.width) - Math.max(view.left, 0);
            const height = Math.min(view.bottom, geometry.screen.height) - Math.max(view.top, 0);
            const neededX = node.left < view.left + 8 ? view.left + 8 - node.left :
                node.right > view.right - 8 ? view.right - 8 - node.right : 0;
            const neededY = node.top < view.top + 8 ? view.top + 8 - node.top :
                node.bottom > view.bottom - 8 ? view.bottom - 8 - node.bottom : 0;
            const dx = Math.max(-width * .45, Math.min(width * .45, neededX));
            const dy = Math.max(-height * .45, Math.min(height * .45, neededY));
            await drag(await blankPoint(dx, dy), dx, dy);
        }
        const reachedPresent = await visible(present);
        if (!reachedPresent) {
            panGeometry.push(await presentGeometry());
            console.error('Present pointer-drag geometry:', JSON.stringify(panGeometry, null, 2));
        }
        assert.equal(reachedPresent, true, 'blank-space pointer dragging must reach the complete far-right node');
        console.log('Present drag geometry:', JSON.stringify({before: panGeometry[0], after: await presentGeometry()}));
        await screenshot('-right');
        await present.click();
        assert.equal(JSON.parse(await page.locator('#detail').textContent()).name, 'WindowSDL3.Present');
        assert.deepEqual(await exportMetadata(), exportedFit,
            'zoomed and panned SVG export must retain the original complete graph, not the camera crop');

        // Wheel zoom needs no modifier and preserves the graph point under the cursor.
        await canvas.scrollIntoViewIfNeeded();
        const cursor = await blankPoint(0, 0);
        await page.mouse.move(cursor.x, cursor.y);
        const graphPointAtCursor = async () => canvas.evaluate((wrap, cursor) => {
            const root = wrap.querySelector('svg');
            const point = new DOMPoint(cursor.x, cursor.y).matrixTransform(root.getScreenCTM().inverse());
            return {x: point.x, y: point.y};
        }, cursor);
        const anchor = await graphPointAtCursor();
        const plainWheelZoom = await zoomLabel(), beforeWheel = await transform();
        await page.mouse.wheel(0, -60);
        await page.waitForFunction(label => document.getElementById('zoom-label').textContent !== label, plainWheelZoom);
        const afterPlainAnchor = await graphPointAtCursor();
        assert.ok((await transform()).a > beforeWheel.a, 'ordinary wheel without modifiers must zoom in');
        assert.ok(Math.abs(afterPlainAnchor.x - anchor.x) < 1 && Math.abs(afterPlainAnchor.y - anchor.y) < 1,
            'ordinary wheel must preserve both graph coordinates under the cursor');
        const modifierWheelZoom = await zoomLabel();
        await page.keyboard.down('Control');
        try { await page.mouse.wheel(0, 60); }
        finally { await page.keyboard.up('Control'); }
        await page.waitForFunction(label => document.getElementById('zoom-label').textContent !== label, modifierWheelZoom);
        const afterAnchor = await graphPointAtCursor();
        assert.ok(Math.abs(afterAnchor.x - anchor.x) < 1 && Math.abs(afterAnchor.y - anchor.y) < 1,
            'modifier-wheel must preserve both graph coordinates under the cursor');

        await page.locator('#layer').selectOption('backend');
        await fit();
        assert.ok(await nodes.count() > 22, 'backend layer must exercise the larger real graph');
        await zoomIn();
        await page.locator('#layer').selectOption('logical');
        await fit(22);
        const otherGraph = await page.evaluate(world => [...model.graphs.entries()].find(([id, value]) =>
            id !== world && value.availability === 'available' && value.nodes?.length)?.[0], world);
        assert.ok(otherGraph, 'the real export must also contain the Static graph');
        await zoomIn();
        await page.locator('#graph').selectOption(otherGraph);
        await fit(0);
        await page.locator('#graph').selectOption(world);
        await fit(22);

        const desktopZoom = await zoomLabel();
        await page.setViewportSize({width: 390, height: 844});
        await fit(22);
        assert.notEqual(await zoomLabel(), desktopZoom, 'fit must follow a mobile resize');
        assert.equal(await visible(present), true);
        await screenshot('-mobile');
        await page.setViewportSize({width: 1440, height: 1050});
        await page.waitForFunction(label => document.getElementById('zoom-label').textContent === label, desktopZoom);
        await fit(22);
        assert.equal(await zoomLabel(), desktopZoom);
        assert.deepEqual(errors, []);
        assert.deepEqual(remote, []);
        console.log('PASS: real 22-node crowd DAG; fit-state free blank pan; right-button/node non-pan; keyboard; reach Present; full SVG export; wheel; graph/layer reset; desktop/mobile resize; offline.');
    } finally { await browser.close(); }
}
main().catch(error => {console.error(error);process.exitCode = 1;});
