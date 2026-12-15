#!/usr/bin/env python
# -*- coding: utf-8 -*-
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

# @file    runner.py
# @author  dubsector
# @date    2026-12-15

"""
The scenario of the WebAssembly build of libsumo (build_config/wasm). This test
runs the same steps as build_config/wasm/test_libsumo.js does with the
WebAssembly module, which compares its results with the output of this test.
"""

from __future__ import print_function
from __future__ import absolute_import
import os
import sys

if "SUMO_HOME" in os.environ:
    sys.path.append(os.path.join(os.environ["SUMO_HOME"], "tools"))
import traci  # noqa
import sumolib  # noqa

traci.start([sumolib.checkBinary('sumo'), "-c", "sumo.sumocfg", "--no-step-log"])
departed = 0
arrived = 0
maxRunning = 0
steps = 0
inspected = False
while traci.simulation.getMinExpectedNumber() > 0 and traci.simulation.getTime() < 300:
    traci.simulationStep()
    steps += 1
    departed += traci.simulation.getDepartedNumber()
    arrived += traci.simulation.getArrivedNumber()
    maxRunning = max(maxRunning, traci.vehicle.getIDCount())
    if not inspected and steps >= 60:
        fresh = traci.simulation.getDepartedIDList()
        if fresh:
            inspected = True
            # slow down a vehicle for a few steps, like the WebAssembly test does
            traci.vehicle.setSpeed(fresh[0], 3.0)
            for _ in range(5):
                traci.simulationStep()
                steps += 1
            print("inspected vehicle %s speed %.2f" % (fresh[0], traci.vehicle.getSpeed(fresh[0])))
            traci.vehicle.setSpeed(fresh[0], -1)
print("simulated %s steps, %s vehicles departed, %s arrived, at most %s at the same time" %
      (steps, departed, arrived, maxRunning))
print("traffic light A1 state", traci.trafficlight.getRedYellowGreenState("A1"))
traci.close()
