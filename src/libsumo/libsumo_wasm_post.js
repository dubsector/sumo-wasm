// Eclipse SUMO, Simulation of Urban MObility; see https://eclipse.dev/sumo
// Copyright (C) 2026-2026 German Aerospace Center (DLR) and others.
// This program and the accompanying materials are made available under the
// terms of the Eclipse Public License 2.0 which is available at
// https://www.eclipse.org/legal/epl-2.0/
// This Source Code may also be made available under the following Secondary
// Licenses when the conditions for such availability set forth in the Eclipse
// Public License 2.0 are satisfied: GNU General Public License, version 2
// or later which is available at
// https://www.gnu.org/licenses/old-licenses/gpl-2.0-standalone.html
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// @file    libsumo_wasm_post.js
// @date    14.12.2026
//
// Appended to libsumo.js by the linker (--post-js). Wraps every function of
// the libsumo domains so that
//  - a libsumo error parked by the C++ side (see recordCurrentError in
//    libsumo_wasm.cpp) is thrown as an Error named TraCIError, after the
//    WebAssembly call has returned and cleaned up its stack, and
//  - a call with the wrong number of arguments fails with a message saying
//    how many are expected (embind cannot express C++ default arguments, so
//    every parameter has to be passed).

(function () {
    const domains = ['Simulation', 'Edge', 'Lane', 'Junction', 'Route', 'Vehicle', 'VehicleType', 'Person',
                     'TrafficLight', 'InductionLoop', 'LaneArea', 'MultiEntryExit', 'Poi', 'Polygon'];

    function wrap(domainName, name, fn) {
        const expected = fn.argCount;
        const wrapped = function (...args) {
            if (expected !== undefined && args.length !== expected) {
                throw new TypeError(`${domainName}.${name} expects ${expected} argument${expected === 1 ? '' : 's'} ` +
                                    `but got ${args.length} (optional arguments of the C++ API have to be passed as well)`);
            }
            const result = fn.apply(this, args);
            const message = Module['__libsumoError'];
            if (message !== undefined) {
                Module['__libsumoError'] = undefined;
                const error = new Error(message);
                error.name = 'TraCIError';
                throw error;
            }
            return result;
        };
        Object.defineProperty(wrapped, 'name', {value: name});
        wrapped.argCount = expected;
        return wrapped;
    }

    function wrapAll() {
        for (const domainName of domains) {
            const domain = Module[domainName];
            if (!domain) {
                continue;
            }
            for (const name of Object.getOwnPropertyNames(domain)) {
                const fn = domain[name];
                if (typeof fn === 'function' && name !== 'prototype' && !fn.__libsumoWrapped) {
                    domain[name] = wrap(domainName, name, fn);
                    domain[name].__libsumoWrapped = true;
                }
            }
        }
    }

    // this code runs at the end of the module factory; depending on the
    // Emscripten version and on whether the WebAssembly was instantiated
    // synchronously the runtime may or may not be initialized yet
    if (Module['Simulation']) {
        wrapAll();
    } else {
        const userCallback = Module['onRuntimeInitialized'];
        Module['onRuntimeInitialized'] = function () {
            wrapAll();
            if (userCallback) {
                userCallback();
            }
        };
    }
})();
