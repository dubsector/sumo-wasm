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

// @file    test_libsumo.js
// @author  Masaya Kataoka
// @date    17.09.2026
//
// Smoke test for the WebAssembly build of libsumo, run it with
//   node test_libsumo.js [path/to/libsumo.js] [path/to/scenario-dir]

'use strict';

const fs = require('fs');
const path = require('path');
const assert = require('assert');

const modulePath = path.resolve(process.argv[2] || path.join(__dirname, '..', '..', 'build-wasm', 'bin', 'libsumo.js'));
// the scenario is a regular test, whose expected output (from the native build) this test compares with
const scenarioDir = path.resolve(process.argv[3] || path.join(__dirname, '..', '..', 'tests', 'complex', 'traci', 'misc', 'wasm_example'));
const expectedOutput = fs.readFileSync(path.join(scenarioDir, 'output.complex'), 'utf8');

const createLibsumo = require(modulePath);

function checkClose(actual, expected, tolerance, what) {
    assert.ok(Math.abs(actual - expected) <= tolerance,
        `${what}: expected ${expected} +/- ${tolerance} but got ${actual}`);
}

createLibsumo().then((libsumo) => {
    // the simulation reads its input from the in memory file system
    libsumo.FS.mkdir('/scenario');
    for (const name of fs.readdirSync(scenarioDir)) {
        if (fs.statSync(path.join(scenarioDir, name)).isFile()) {
            libsumo.FS.writeFile('/scenario/' + name, fs.readFileSync(path.join(scenarioDir, name)));
        }
    }

    const version = libsumo.Simulation.getVersion();
    console.log(`${version.softwareVersion} (TraCI API version ${version.apiVersion})`);

    libsumo.Simulation.load(['-c', '/scenario/sumo.sumocfg', '--no-step-log', '--xml-validation', 'never']);
    assert.ok(libsumo.Simulation.isLoaded(), 'simulation should be loaded');

    // --- the network is available right after loading ---
    const edges = libsumo.Edge.getIDList();
    assert.ok(Array.isArray(edges), 'getIDList should return a plain array');
    assert.ok(edges.length > 0, 'the network should have edges');
    assert.strictEqual(edges.length, libsumo.Edge.getIDCount());
    console.log(`network: ${edges.length} edges, ${libsumo.Lane.getIDCount()} lanes, ` +
                `${libsumo.Junction.getIDCount()} junctions, ${libsumo.TrafficLight.getIDCount()} traffic lights`);

    const someLane = libsumo.Lane.getIDList()[0];
    assert.ok(libsumo.Lane.getLength(someLane) > 0, 'lanes should have a length');
    const shape = libsumo.Lane.getShape(someLane);
    assert.ok(shape.length >= 2, 'a lane shape needs at least two points');
    assert.strictEqual(typeof shape[0].x, 'number', 'shape points are {x, y, z} objects');

    const boundary = libsumo.Simulation.getNetBoundary();
    assert.strictEqual(boundary.length, 2, 'the net boundary is given by two points');

    // --- run the simulation ---
    checkClose(libsumo.Simulation.getDeltaT(), 1.0, 1e-9, 'default step length');

    let maxRunning = 0;
    let departed = 0;
    let arrived = 0;
    let steps = 0;

    function step() {
        libsumo.Simulation.step(0);
        steps++;
    }

    function inspectVehicle(vehID) {
        const position = libsumo.Vehicle.getPosition(vehID);
        assert.strictEqual(typeof position.x, 'number');
        assert.ok(libsumo.Vehicle.getSpeed(vehID) >= 0);
        assert.ok(libsumo.Vehicle.getRoute(vehID).length > 0, 'a vehicle has a route');
        assert.ok(edges.includes(libsumo.Vehicle.getRoadID(vehID)) ||
                  libsumo.Vehicle.getRoadID(vehID).startsWith(':'), 'the vehicle is on a known edge');
        assert.strictEqual(typeof libsumo.Vehicle.getTypeID(vehID), 'string');
        assert.ok(Array.isArray(libsumo.Vehicle.getNextTLS(vehID)));
        const leader = libsumo.Vehicle.getLeader(vehID, 100);
        assert.strictEqual(typeof leader.id, 'string');
        assert.strictEqual(typeof leader.dist, 'number');

        libsumo.Vehicle.setParameter(vehID, 'wasm.test', 'hello');
        assert.strictEqual(libsumo.Vehicle.getParameter(vehID, 'wasm.test'), 'hello');

        // setting values has to become visible in the following steps, the
        // vehicle needs a few of them because setSpeed respects its maximum
        // acceleration and deceleration
        libsumo.Vehicle.setSpeed(vehID, 3.0);
        for (let i = 0; i < 5; i++) {
            step();
        }
        assert.ok(libsumo.Vehicle.getIDList().includes(vehID), 'the inspected vehicle is still running');
        checkClose(libsumo.Vehicle.getSpeed(vehID), 3.0, 1e-6, 'speed set via setSpeed');
        assert.ok(expectedOutput.includes(`inspected vehicle ${vehID} speed 3.00`), 'the same vehicle as in the native build');
        libsumo.Vehicle.setSpeed(vehID, -1);
        console.log(`inspected vehicle ${vehID} of type ${libsumo.Vehicle.getTypeID(vehID)} ` +
                    `on edge ${libsumo.Vehicle.getRoadID(vehID)}`);
    }

    let inspected = false;
    while (libsumo.Simulation.getMinExpectedNumber() > 0 && libsumo.Simulation.getTime() < 300) {
        step();
        departed += libsumo.Simulation.getDepartedNumber();
        arrived += libsumo.Simulation.getArrivedNumber();
        maxRunning = Math.max(maxRunning, libsumo.Vehicle.getIDCount());

        if (!inspected && steps >= 60) {
            // inspect a vehicle which has just departed, so that it is
            // guaranteed to stay in the network for the next few steps
            const fresh = libsumo.Simulation.getDepartedIDList();
            if (fresh.length > 0) {
                inspected = true;
                inspectVehicle(fresh[0]);
            }
        }
    }
    const summary = `simulated ${steps} steps, ${departed} vehicles departed, ${arrived} arrived, ` +
                    `at most ${maxRunning} at the same time`;
    console.log(summary);
    assert.ok(expectedOutput.includes(summary), 'the simulation should match the native build (output.complex)');
    assert.ok(departed > 0, 'vehicles should have departed');
    assert.ok(arrived > 0, 'vehicles should have arrived');

    // --- traffic lights ---
    const tlsIDs = libsumo.TrafficLight.getIDList();
    if (tlsIDs.length > 0) {
        const tlsID = tlsIDs[0];
        const state = libsumo.TrafficLight.getRedYellowGreenState(tlsID);
        assert.ok(expectedOutput.includes(`traffic light ${tlsID} state ${state}`), 'the signal state should match the native build');
        assert.ok(state.length > 0, 'a traffic light has a state string');
        const logics = libsumo.TrafficLight.getAllProgramLogics(tlsID);
        assert.ok(logics.length > 0 && logics[0].phases.length > 0, 'a traffic light has phases');
        assert.strictEqual(typeof logics[0].phases[0].state, 'string');
        const allRed = 'r'.repeat(state.length);
        libsumo.TrafficLight.setRedYellowGreenState(tlsID, allRed);
        assert.strictEqual(libsumo.TrafficLight.getRedYellowGreenState(tlsID), allRed);
        // the program logic has to survive a round trip through JavaScript
        const logic = logics[0];
        assert.strictEqual(typeof logic.subParameter, 'object');
        logic.phases[0].duration += 1;
        libsumo.TrafficLight.setProgramLogic(tlsID, logic);
        const readBack = libsumo.TrafficLight.getAllProgramLogics(tlsID)
            .find((l) => l.programID === logic.programID);
        assert.strictEqual(readBack.phases.length, logic.phases.length);
        checkClose(readBack.phases[0].duration, logic.phases[0].duration, 1e-6, 'phase duration round trip');
        assert.strictEqual(readBack.phases[0].state, logic.phases[0].state);

        console.log(`traffic light ${tlsID}: ${logic.phases.length} phases, state ${state}`);
    }

    // --- errors arrive as regular JavaScript errors ---
    try {
        libsumo.Vehicle.getSpeed('no-such-vehicle');
        assert.fail('asking for an unknown vehicle should throw');
    } catch (error) {
        if (error instanceof assert.AssertionError) {
            throw error;
        }
        assert.ok(error instanceof Error, 'libsumo errors should be Error instances');
        assert.strictEqual(error.name, 'TraCIError', 'libsumo errors should be named TraCIError');
        assert.ok(error.message.length > 0, 'libsumo errors should carry a message');
        console.log(`error handling: ${error.name}: ${error.message}`);
    }

    // --- many errors in a row do not exhaust the WebAssembly stack ---
    for (let i = 0; i < 1000000; i++) {
        try {
            libsumo.Vehicle.getSpeed('no-such-vehicle');
        } catch (error) {
            // expected
        }
    }
    libsumo.Simulation.step(0);

    // --- a wrong number of arguments is reported as such ---
    assert.throws(() => libsumo.Vehicle.getSpeed(), /expects 1 argument/);

    // --- every function of the C++ API is bound ---
    const api = libsumo.__libsumoApi;
    let functionCount = 0;
    for (const domain of Object.keys(api)) {
        for (const name of Object.keys(api[domain])) {
            assert.strictEqual(typeof libsumo[domain][name], 'function', `${domain}.${name} should be bound`);
            functionCount++;
        }
    }
    assert.ok(functionCount > 800, 'the whole API should be bound');
    assert.strictEqual(libsumo.constants.VAR_SPEED, 0x40, 'the TraCI constants are available');

    // --- optional arguments can be left out ---
    libsumo.Route.add('wasm_route', [edges[0]]);
    libsumo.Vehicle.add('wasm_vehicle', 'wasm_route');
    assert.strictEqual(libsumo.Vehicle.getTypeID('wasm_vehicle'), 'DEFAULT_VEHTYPE', 'the default type is filled in');
    libsumo.Vehicle.add('wasm_vehicle2', 'wasm_route', 'car', 'now', 'first', 'base', '0');
    assert.throws(() => libsumo.Vehicle.add('only_one_argument'), /expects 2 to 19 arguments/);
    const someVehicle = libsumo.Vehicle.getIDList()[0];
    assert.strictEqual(typeof libsumo.Vehicle.getPosition(someVehicle, true).z, 'number', 'an optional argument can be given');

    // --- overloads with the same number of arguments are told apart by the kind of the arguments ---
    const lane = libsumo.Lane.getIDList().find((l) => !l.startsWith(':'));
    libsumo.Lane.setDisallowed(lane, ['bicycle', 'pedestrian']);
    assert.deepStrictEqual(libsumo.Lane.getDisallowed(lane).sort(), ['bicycle', 'pedestrian'], 'a list of classes');
    libsumo.Lane.setDisallowed(lane, 'bicycle');
    assert.deepStrictEqual(libsumo.Lane.getDisallowed(lane), ['bicycle'], 'a single class');
    libsumo.Lane.setDisallowed(lane, []);
    const currentEdge = libsumo.Vehicle.getRoadID(someVehicle);
    assert.ok(!currentEdge.startsWith(':'), `${someVehicle} should not be on a junction`);
    // the edges already passed stay in the route
    libsumo.Vehicle.setRoute(someVehicle, [currentEdge]);
    assert.strictEqual(libsumo.Vehicle.getRoute(someVehicle).at(-1), currentEdge, 'setRoute with a list of edges');
    libsumo.Vehicle.setRoute(someVehicle, currentEdge);
    assert.strictEqual(libsumo.Vehicle.getRoute(someVehicle).at(-1), currentEdge, 'setRoute with a single edge');

    // --- subscriptions ---
    const C = libsumo.constants;
    const subscribed = libsumo.Vehicle.getIDList()[0];
    libsumo.Vehicle.subscribe(subscribed, [C.VAR_SPEED, C.VAR_POSITION, C.VAR_ROAD_ID]);
    libsumo.Vehicle.subscribe(subscribed, [C.VAR_LEADER], C.INVALID_DOUBLE_VALUE, C.INVALID_DOUBLE_VALUE,
                              {[C.VAR_LEADER]: 50});
    libsumo.Simulation.subscribe([C.VAR_DEPARTED_VEHICLES_IDS, C.VAR_TIME]);
    libsumo.Edge.subscribeContext(edges[0], C.CMD_GET_VEHICLE_VARIABLE, 100, [C.VAR_SPEED]);
    libsumo.Simulation.step(0);
    const results = libsumo.Vehicle.getSubscriptionResults(subscribed);
    checkClose(results[C.VAR_SPEED], libsumo.Vehicle.getSpeed(subscribed), 1e-9, 'subscribed speed');
    checkClose(results[C.VAR_POSITION].x, libsumo.Vehicle.getPosition(subscribed).x, 1e-9, 'subscribed position');
    assert.strictEqual(results[C.VAR_ROAD_ID], libsumo.Vehicle.getRoadID(subscribed));
    assert.strictEqual(typeof results[C.VAR_LEADER].dist, 'number', 'a leader subscription gives {id, dist} like getLeader');
    assert.ok(subscribed in libsumo.Vehicle.getAllSubscriptionResults());
    const simResults = libsumo.Simulation.getSubscriptionResults();
    checkClose(simResults[C.VAR_TIME], libsumo.Simulation.getTime(), 1e-9, 'subscribed time');
    assert.ok(Array.isArray(simResults[C.VAR_DEPARTED_VEHICLES_IDS]));
    assert.strictEqual(typeof libsumo.Edge.getContextSubscriptionResults(edges[0]), 'object');
    libsumo.Vehicle.unsubscribe(subscribed);
    libsumo.Simulation.step(0);
    assert.ok(!(subscribed in libsumo.Vehicle.getAllSubscriptionResults()), 'unsubscribe removes the results');
    console.log(`subscriptions: ${Object.keys(results).length} vehicle variables, ${functionCount} functions bound`);

    // --- writing output works through the in memory file system ---
    libsumo.Simulation.saveState('/scenario/state.xml');
    assert.ok(libsumo.FS.readFile('/scenario/state.xml').length > 0, 'the state file should not be empty');

    libsumo.Simulation.close();
    assert.ok(!libsumo.Simulation.isLoaded(), 'the simulation should be closed');

    console.log('\nall checks passed');
}).catch((error) => {
    console.error(error);
    process.exitCode = 1;
});
