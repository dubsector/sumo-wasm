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
// @author  dubsector
// @date    14.12.2026
//
// Appended to libsumo.js by the linker (--post-js). Wraps every function of
// the libsumo domains so that
//  - optional arguments can be left out like in the other libsumo bindings:
//    the default values of the C++ API are filled in from the table which
//    tools/build_config/libsumoWasmBindings.py generated from the headers
//    (prepended with --pre-js as Module.__libsumoApi),
//  - a call with an unsuitable number of arguments fails with a message saying
//    how many are expected,
//  - the overloads of the C++ API (Simulation.subscribe and
//    Simulation.getSubscriptionResults) are picked by their arguments, and
//  - a libsumo error parked by the C++ side (see recordCurrentError in
//    libsumo_wasm.cpp) is thrown as an Error named TraCIError, after the
//    WebAssembly call has returned and cleaned up its stack.

(function () {
    function copy(value) {
        return typeof value === 'object' && value !== null ? JSON.parse(JSON.stringify(value)) : value;
    }

    function describe(variants) {
        return variants.map(([, total, required]) => required === total ? `${total}` : `${required} to ${total}`).join(' or ');
    }

    function matches(value, kind) {
        switch (kind) {
            case 's': return typeof value === 'string';
            case 'a': return Array.isArray(value);
            case 'n': return typeof value === 'number' || typeof value === 'boolean';
            default: return typeof value === 'object' && value !== null && !Array.isArray(value);
        }
    }

    function wrap(domainName, name, domain, variants) {
        const targets = variants.map(([boundName, total, required, kinds, defaults]) =>
            ({fn: domain[boundName], total, required, kinds, defaults}));
        const wrapped = function (...args) {
            // the first overload whose argument count and kinds fit, else the first whose count fits
            // (the binding then reports the wrong argument)
            let target = null;
            for (const candidate of targets) {
                if (args.length >= candidate.required && args.length <= candidate.total) {
                    if (targets.length === 1 || args.every((arg, i) => matches(arg, candidate.kinds[i]))) {
                        target = candidate;
                        break;
                    }
                    if (target === null) {
                        target = candidate;
                    }
                }
            }
            if (target === null) {
                throw new TypeError(`${domainName}.${name} expects ${describe(variants)} argument${variants.length === 1 && variants[0][1] === 1 ? '' : 's'} but got ${args.length}`);
            }
            for (let i = args.length; i < target.total; i++) {
                args.push(copy(target.defaults[i - target.required]));
            }
            const result = target.fn.apply(this, args);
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
        wrapped.argCount = Math.max(...variants.map((v) => v[1]));
        wrapped.requiredArgCount = Math.min(...variants.map((v) => v[2]));
        wrapped.__libsumoWrapped = true;
        return wrapped;
    }

    function wrapAll() {
        const api = Module['__libsumoApi'];
        for (const domainName of Object.keys(api)) {
            const domain = Module[domainName];
            if (!domain) {
                continue;
            }
            for (const name of Object.keys(api[domainName])) {
                const variants = api[domainName][name];
                if (domain[name] && domain[name].__libsumoWrapped) {
                    continue;
                }
                const wrapped = wrap(domainName, name, domain, variants);
                for (const [boundName] of variants) {
                    if (boundName !== name) {
                        delete domain[boundName];
                    }
                }
                domain[name] = wrapped;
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
