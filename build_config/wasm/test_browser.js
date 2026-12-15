#!/usr/bin/env node
// Eclipse SUMO, Simulation of Urban MObility; see https://eclipse.dev/sumo
// Copyright (C) 2012-2026 German Aerospace Center (DLR) and others.
// This program and the accompanying materials are made available under the
// terms of the Eclipse Public License 2.0 which is available at
// https://www.eclipse.org/legal/epl-2.0/
// This Source Code may also be made available under the following Secondary
// Licenses when the conditions for such availability set forth in the Eclipse
// Public License 2.0 are satisfied: GNU General Public License, version 2
// or later which is available at
// https://www.gnu.org/licenses/old-licenses/gpl-2.0-standalone.html
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// @file    test_browser.js
// @author  dubsector
// @date    2026-12-15
//
// Runs the WebAssembly libsumo in real browsers (via Playwright) on the
// scenario of the TraCI test traci/misc/wasm_example and compares the result
// with the output of the native build.
//
// Usage: node test_browser.js [path/to/libsumo.js] [chromium|firefox|webkit ...]

'use strict';

const fs = require('fs');
const http = require('http');
const path = require('path');
const assert = require('assert');
const playwright = require('playwright');

const modulePath = path.resolve(process.argv[2] || path.join(__dirname, '..', '..', 'build-wasm', 'bin', 'libsumo.js'));
const engines = process.argv.length > 3 ? process.argv.slice(3) : ['chromium', 'firefox', 'webkit'];
const scenarioDir = path.join(__dirname, '..', '..', 'tests', 'complex', 'traci', 'misc', 'wasm_example');
const SCENARIO = ['sumo.sumocfg', 'net.net.xml', 'input_routes.rou.xml'];
const expectedOutput = fs.readFileSync(path.join(scenarioDir, 'output.complex'), 'utf8');

const PAGE = `<!DOCTYPE html>
<html><head><meta charset="utf-8"><title>libsumo browser test</title></head>
<body><script src="libsumo.js"></script></body></html>`;

// the same scenario run as runner.py of the TraCI test, executed inside the page
async function runScenario(files) {
    const libsumo = await createLibsumo();
    libsumo.FS.mkdir('/scenario');
    for (const f of files) {
        const response = await fetch('scenario/' + f);
        libsumo.FS.writeFile('/scenario/' + f, new Uint8Array(await response.arrayBuffer()));
    }
    const lines = [];
    libsumo.Simulation.load(['-c', '/scenario/sumo.sumocfg', '--no-step-log']);
    let departed = 0, arrived = 0, maxRunning = 0, steps = 0, inspected = false;
    while (libsumo.Simulation.getMinExpectedNumber() > 0 && libsumo.Simulation.getTime() < 300) {
        libsumo.Simulation.step();
        steps++;
        departed += libsumo.Simulation.getDepartedNumber();
        arrived += libsumo.Simulation.getArrivedNumber();
        maxRunning = Math.max(maxRunning, libsumo.Vehicle.getIDCount());
        if (!inspected && steps >= 60) {
            const fresh = libsumo.Simulation.getDepartedIDList();
            if (fresh.length > 0) {
                inspected = true;
                libsumo.Vehicle.setSpeed(fresh[0], 3);
                for (let i = 0; i < 5; i++) {
                    libsumo.Simulation.step();
                    steps++;
                }
                lines.push(`inspected vehicle ${fresh[0]} speed ${libsumo.Vehicle.getSpeed(fresh[0]).toFixed(2)}`);
                libsumo.Vehicle.setSpeed(fresh[0], -1);
            }
        }
    }
    lines.push(`simulated ${steps} steps, ${departed} vehicles departed, ${arrived} arrived, ` +
               `at most ${maxRunning} at the same time`);
    lines.push(`traffic light A1 state ${libsumo.TrafficLight.getRedYellowGreenState('A1')}`);
    let error = null;
    try {
        libsumo.Vehicle.getSpeed('no such vehicle');
    } catch (e) {
        error = `${e.name}: ${e.message}`;
    }
    const result = {lines, error, version: libsumo.Simulation.getVersion()};
    libsumo.Simulation.close();
    return result;
}

function serve() {
    const files = {
        '/': ['text/html', Buffer.from(PAGE)],
        '/libsumo.js': ['text/javascript', modulePath],
        '/libsumo.wasm': ['application/wasm', modulePath.replace(/\.js$/, '.wasm')],
    };
    for (const f of SCENARIO) {
        files['/scenario/' + f] = ['application/xml', path.join(scenarioDir, f)];
    }
    const server = http.createServer((request, response) => {
        const entry = files[request.url];
        if (!entry) {
            response.writeHead(404);
            response.end();
            return;
        }
        response.writeHead(200, {'Content-Type': entry[0]});
        response.end(Buffer.isBuffer(entry[1]) ? entry[1] : fs.readFileSync(entry[1]));
    });
    return new Promise((resolve) => server.listen(0, '127.0.0.1', () => resolve(server)));
}

(async () => {
    const server = await serve();
    const url = `http://127.0.0.1:${server.address().port}/`;
    let failed = 0;
    for (const engine of engines) {
        let browser;
        try {
            browser = await playwright[engine].launch();
            const page = await browser.newPage();
            const pageErrors = [];
            page.on('pageerror', (e) => pageErrors.push(e.message));
            await page.goto(url);
            await page.waitForFunction(() => typeof createLibsumo === 'function');
            const start = Date.now();
            const result = await page.evaluate(runScenario, SCENARIO);
            const seconds = (Date.now() - start) / 1000;
            for (const line of result.lines) {
                assert.ok(expectedOutput.includes(line), `${engine}: '${line}' differs from the native output`);
            }
            assert.match(result.error || '', /^TraCIError: .*no such vehicle/, `${engine}: unexpected error ${result.error}`);
            assert.deepStrictEqual(pageErrors, [], `${engine}: errors on the page`);
            console.log(`${engine} ${browser.version()}: ok in ${seconds.toFixed(1)} s (${result.lines.join('; ')})`);
        } catch (e) {
            failed++;
            console.error(`${engine}: FAILED ${e.message}`);
        } finally {
            if (browser) {
                await browser.close();
            }
        }
    }
    server.close();
    process.exit(failed ? 1 : 0);
})();
