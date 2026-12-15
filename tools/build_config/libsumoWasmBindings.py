#!/usr/bin/env python
# Eclipse SUMO, Simulation of Urban MObility; see https://eclipse.dev/sumo
# Copyright (C) 2026-2026 German Aerospace Center (DLR) and others.
# This program and the accompanying materials are made available under the
# terms of the Eclipse Public License 2.0 which is available at
# https://www.eclipse.org/legal/epl-2.0/
# This Source Code may also be made available under the following Secondary
# Licenses when the conditions for such availability set forth in the Eclipse
# Public License 2.0 are satisfied: GNU General Public License, version 2
# or later which is available at
# https://www.gnu.org/licenses/old-licenses/gpl-2.0-standalone.html
# SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

# @file    libsumoWasmBindings.py
# @author  dubsector
# @date    2026-12-15

"""
Generates the embind registrations of the WebAssembly build of libsumo from the
libsumo headers, the same way SWIG reads them for the other language bindings:
everything inside "#ifndef SWIG" is skipped and the LIBSUMO_* API macros are
expanded.

Writes
 - <output>.h: one EMSCRIPTEN_BINDINGS block per domain, included by libsumo_wasm.cpp
 - <output>.js: the number of required arguments and the default values of the
   optional ones for every function together with the TraCI constants, used by
   libsumo_wasm_post.js

Functions which cannot work in the browser (connecting to or starting another
SUMO process) are left out, as are functions taking a parameter type which has
no JavaScript representation. The script fails on default values it cannot
translate, so that a new kind of default does not go unnoticed.
"""
from __future__ import absolute_import
from __future__ import print_function

import json
import os
import re
import sys

DOMAINS = ["Simulation", "Edge", "Lane", "Junction", "Route", "Vehicle", "VehicleType", "Person",
           "TrafficLight", "InductionLoop", "LaneArea", "MultiEntryExit", "POI", "Polygon",
           "BusStop", "Calibrator", "ChargingStation", "MeanData", "OverheadWire", "ParkingArea",
           "Rerouter", "RouteProbe", "VariableSpeedSign"]
# names of the JavaScript objects which differ from the C++ class
JS_NAMES = {"POI": "Poi"}
# functions which only make sense for a TraCI connection to another process
SKIP = {
    ("Simulation", "init"), ("Simulation", "start"), ("Simulation", "switchConnection"),
    ("Simulation", "setOrder"),
}
# functions with a hand written wrapper in libsumo_wasm.cpp
OVERRIDES = {
    ("Simulation", "load"): "simulationLoad",
    ("Simulation", "getVersion"): "simulationGetVersion",
    ("Vehicle", "getLeader"): "vehicleGetLeader",
    ("Vehicle", "getFollower"): "vehicleGetFollower",
}
UNSUPPORTED_TYPES = ("FILE*", "void*")


def strip_comments(text):
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    return re.sub(r'//[^\n]*', '', text)


def drop_non_swig(text):
    """removes the parts SWIG does not see, i.e. everything inside #ifndef SWIG"""
    result = []
    skip = 0
    for line in text.split('\n'):
        directive = line.strip()
        if directive.startswith('#if'):
            if skip:
                skip += 1
            elif re.match(r'#ifndef\s+SWIG\b', directive) or re.match(r'#if\s+!\s*defined\s*\(\s*SWIG\s*\)', directive):
                skip = 1
            continue
        if directive.startswith('#else'):
            if skip == 1:
                skip = 0
            continue
        if directive.startswith('#endif'):
            if skip:
                skip -= 1
            continue
        if not skip:
            result.append(line)
    return '\n'.join(result)


def split_top_level(text, sep=','):
    parts = []
    depth = 0
    current = ''
    for char in text:
        if char in '<({':
            depth += 1
        elif char in '>)}':
            depth -= 1
        if char == sep and depth == 0:
            parts.append(current.strip())
            current = ''
        else:
            current += char
    if current.strip():
        parts.append(current.strip())
    return parts


def read_constants(header):
    constants = {}
    for match in re.finditer(r'TRACI_CONST\s+(int|double)\s+(\w+)\s*=\s*([^;]+);', strip_comments(open(header).read())):
        value = match.group(3).strip()
        constants[match.group(2)] = float(value) if match.group(1) == "double" else int(value, 0)
    return constants


def read_macros(src_dir):
    macros = {}
    for header in ("TraCIDefs.h", "VehicleType.h"):
        text = strip_comments(open(os.path.join(src_dir, header)).read())
        for match in re.finditer(r'#define\s+(LIBSUMO_\w+)\s*\\\n(.*?)(?<!\\)\n', text, re.S):
            macros[match.group(1)] = match.group(2).replace('\\\n', '\n')
    return macros


def parse_domain(src_dir, domain, macros):
    text = drop_non_swig(strip_comments(open(os.path.join(src_dir, domain + ".h")).read()))
    body = re.search(r'class\s+' + domain + r'\b[^{;]*\{(.*)\n\};', text, re.S).group(1)
    for name, definition in macros.items():
        body = re.sub(r'\b' + name + r'\b', definition, body)
    functions = []
    for decl in re.finditer(r'static\s+([^;{()=]*?)\b(\w+)\s*\(', body):
        # the parameter list may contain parentheses and braces in default values
        depth = 1
        end = decl.end()
        while depth:
            depth += {'(': 1, ')': -1}.get(body[end], 0)
            end += 1
        result = ' '.join(decl.group(1).replace('inline', '').split())
        name = decl.group(2)
        if name == "domainID":
            continue
        params = []
        for param in split_top_level(' '.join(body[decl.end():end - 1].split())):
            default = None
            if '=' in param:
                param, default = [p.strip() for p in param.split('=', 1)]
            match = re.match(r'(.*?)\s*\b(\w+)$', param)
            params.append((match.group(1).strip(), match.group(2), default))
        functions.append((result, name, params))
    return functions


def arg_kind(cpp_type):
    """the kind of JavaScript value expected for a parameter: s(tring), a(rray), n(umber) or o(bject)"""
    cpp_type = cpp_type.replace(' ', '')
    if "std::vector" in cpp_type or "TraCIPositionVector" in cpp_type:
        return "a"
    if "std::string" in cpp_type:
        return "s"
    if "libsumo::" in cpp_type:
        return "o"
    return "n"


def js_default(value, constants):
    """translates a C++ default argument into a JavaScript value (as JSON)"""
    if re.match(r'^-?\d+(\.\d*)?$', value):
        return float(value) if '.' in value else int(value)
    if value in ("true", "false"):
        return value == "true"
    if re.match(r'^"[^"]*"$', value):
        return value[1:-1]
    if value.startswith("libsumo::") and value[9:] in constants:
        return constants[value[9:]]
    if value == "std::numeric_limits<double>::max()":
        return 1.7976931348623157e308
    match = re.match(r'^std::vector<\w+>\(\{?([^)}]*)\}?\)$', value)
    if match:
        return [js_default(v.strip(), constants) for v in split_top_level(match.group(1))]
    match = re.match(r'^libsumo::TraCIColor\(([^)]*)\)$', value)
    if match:
        return dict(zip("rgba", [int(v) for v in split_top_level(match.group(1))]))
    if value == "libsumo::TraCIResults()":
        return {}
    raise ValueError("no JavaScript equivalent for the default value '%s'" % value)


def main(src_dir, output):
    constants = read_constants(os.path.join(src_dir, "TraCIConstants.h"))
    macros = read_macros(src_dir)
    cpp = ["// generated by tools/build_config/libsumoWasmBindings.py from the libsumo headers, do not edit", ""]
    api = {}
    skipped = []
    for domain in DOMAINS:
        js_name = JS_NAMES.get(domain, domain)
        cpp.append("struct Js%s {};" % domain)
        cpp.append("EMSCRIPTEN_BINDINGS(libsumo_%s) {" % domain.lower())
        cpp.append('    emscripten::class_<Js%s>("%s")' % (domain, js_name))
        api[js_name] = {}
        functions = {}
        for result, name, params in parse_domain(src_dir, domain, macros):
            if (domain, name) in SKIP or any(t in p[0].replace(' ', '') for p in params for t in UNSUPPORTED_TYPES):
                skipped.append("%s.%s" % (js_name, name))
                continue
            functions.setdefault(name, []).append((result, params))
        for name, variants in functions.items():
            # overloads (Simulation.subscribe, Simulation.getSubscriptionResults, Vehicle.setRoute and
            # the string / list variants of Edge and Lane setAllowed / setDisallowed) are registered
            # under numbered names, libsumo_wasm_post.js picks one by the number and kinds of the arguments
            api[js_name][name] = []
            for index, (result, params) in enumerate(variants):
                bound_name = name if len(variants) == 1 else "%s__%s" % (name, index)
                if (domain, name) in OVERRIDES:
                    target = "&%s" % OVERRIDES[(domain, name)]
                else:
                    signature = "%s(*)(%s)" % (result, ", ".join(p[0] for p in params))
                    target = "static_cast<%s>(&libsumo::%s::%s)" % (signature, domain, name)
                cpp.append('    .class_function("%s", &Guard<%s>::call)' % (bound_name, target))
                required = len([p for p in params if p[2] is None])
                api[js_name][name].append([bound_name, len(params), required, "".join(arg_kind(p[0]) for p in params),
                                           [js_default(p[2], constants) for p in params[required:]]])
        cpp[-1] += ";"
        cpp.append("}")
        cpp.append("")
    with open(output + ".h", "w") as out:
        out.write("\n".join(cpp))
    with open(output + ".js", "w") as out:
        out.write("// generated by tools/build_config/libsumoWasmBindings.py from the libsumo headers, do not edit\n")
        out.write("Module['__libsumoApi'] = %s;\n" % json.dumps(api, sort_keys=True))
        out.write("Module['__libsumoSkipped'] = %s;\n" % json.dumps(skipped))
        out.write("Module['constants'] = %s;\n" % json.dumps(constants, sort_keys=True))


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit("usage: %s <libsumo source dir> <output base name>" % sys.argv[0])
    main(sys.argv[1], sys.argv[2])
