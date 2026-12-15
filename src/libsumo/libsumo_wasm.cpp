/****************************************************************************/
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
/****************************************************************************/
/// @file    libsumo_wasm.cpp
/// @author  Masaya Kataoka
/// @author  dubsector
/// @date    17.09.2026
///
// Embind based JavaScript bindings for libsumo, used by the WebAssembly build
/****************************************************************************/
#include <config.h>

#include <initializer_list>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include <utility>
#include <stdexcept>
#include <type_traits>

#include <emscripten/em_asm.h>
#include <emscripten/bind.h>
#include <emscripten/val.h>

#include <libsumo/TraCIConstants.h>
#include <libsumo/TraCIDefs.h>
#include <libsumo/BusStop.h>
#include <libsumo/Calibrator.h>
#include <libsumo/ChargingStation.h>
#include <libsumo/Edge.h>
#include <libsumo/InductionLoop.h>
#include <libsumo/Junction.h>
#include <libsumo/Lane.h>
#include <libsumo/LaneArea.h>
#include <libsumo/MeanData.h>
#include <libsumo/MultiEntryExit.h>
#include <libsumo/OverheadWire.h>
#include <libsumo/ParkingArea.h>
#include <libsumo/POI.h>
#include <libsumo/Person.h>
#include <libsumo/Polygon.h>
#include <libsumo/Rerouter.h>
#include <libsumo/Route.h>
#include <libsumo/RouteProbe.h>
#include <libsumo/Simulation.h>
#include <libsumo/TrafficLight.h>
#include <libsumo/VariableSpeedSign.h>
#include <libsumo/Vehicle.h>
#include <libsumo/VehicleType.h>
#include <utils/common/MsgHandler.h>
#include <utils/common/iodevices/OutputDevice_String.h>

using emscripten::val;


// ===========================================================================
// plumbing
// ===========================================================================
namespace {

/** @brief Hands the message of the exception being handled to JavaScript.
 *
 * The error is not thrown from here: a JavaScript exception unwinding through
 * WebAssembly frames skips their epilogues, so every such throw would leak a
 * bit of the WebAssembly stack until it overflows into the heap. Instead the
 * message is parked in the module and the JavaScript wrapper installed by
 * libsumo_wasm_post.js throws it as an Error once the call has returned.
 */
void
recordCurrentError() {
    std::string what = "unknown libsumo error";
    try {
        throw;
    } catch (const std::exception& e) {
        what = e.what();
    } catch (...) {}
    EM_ASM({ Module["__libsumoError"] = UTF8ToString($0); }, what.c_str());
}


// ===========================================================================
// value types which have no direct embind representation
// ===========================================================================
/// @brief the result of Vehicle.getLeader / Vehicle.getFollower
struct JsNeighbor {
    std::string id;
    double dist;
};

/// @brief the SUMO version
struct JsVersion {
    int apiVersion;
    std::string softwareVersion;
};


// ===========================================================================
// C++ results to JavaScript values
// ===========================================================================
// Results are turned into plain JavaScript values (Arrays and Objects), so
// that nothing the caller would have to free by hand ends up in a result.
// Plain numbers, strings and the types registered with value_object below are
// handed over by embind directly.
template <typename T, typename... U> constexpr bool isOneOf = (std::is_same_v<T, U> || ...);

template <typename T> constexpr bool isDirect =
    std::is_arithmetic_v<T> || isOneOf<T, std::string, libsumo::TraCIPosition, libsumo::TraCIRoadPosition,
    libsumo::TraCIColor, libsumo::TraCIStage, libsumo::TraCILogic, JsNeighbor, JsVersion>;

/// @brief the types registered with value_object, embind turns them into plain objects
template <typename T> constexpr bool isValueObject =
    isDirect<T> || isOneOf<T, libsumo::TraCILink, libsumo::TraCIConnection, libsumo::TraCIVehicleData,
    libsumo::TraCINextTLSData, libsumo::TraCINextStopData, libsumo::TraCICollision, libsumo::TraCIJunctionFoe,
    libsumo::TraCIPhase, libsumo::TraCIBestLanesData, libsumo::TraCIReservation, libsumo::TraCISignalConstraint>;

val resultToJs(const std::shared_ptr<libsumo::TraCIResult>& result);
val toJs(const libsumo::TraCIPositionVector& shape);
template <typename T> val toJs(const std::vector<T>& values);
template <typename A, typename B> val toJs(const std::pair<A, B>& pair);
template <typename K, typename V> val toJs(const std::map<K, V>& map);
template <typename T> val toJs(const std::shared_ptr<T>& value);

template <typename T>
val toJs(const T& value) {
    static_assert(isValueObject<T>, "no JavaScript conversion for this type");
    return val(value);
}

val toJs(const libsumo::TraCIPositionVector& shape) {
    return toJs(shape.value);
}

template <typename T>
val toJs(const std::vector<T>& values) {
    val result = val::array();
    int index = 0;
    for (const T& value : values) {
        result.set(index++, toJs(value));
    }
    return result;
}

/// @brief pairs become two element Arrays, like the tuples of the Python API
template <typename A, typename B>
val toJs(const std::pair<A, B>& pair) {
    val result = val::array();
    result.set(0, toJs(pair.first));
    result.set(1, toJs(pair.second));
    return result;
}

template <typename K, typename V>
val toJs(const std::map<K, V>& map) {
    val result = val::object();
    for (const auto& item : map) {
        result.set(val(item.first), toJs(item.second));
    }
    return result;
}

template <typename T>
val toJs(const std::shared_ptr<T>& value) {
    if constexpr (std::is_same_v<T, libsumo::TraCIResult>) {
        return resultToJs(value);
    } else {
        return value == nullptr ? val::null() : toJs(*value);
    }
}

template <typename W>
bool convertResult(const std::shared_ptr<libsumo::TraCIResult>& result, val& converted) {
    const std::shared_ptr<W> cast = std::dynamic_pointer_cast<W>(result);
    if (cast == nullptr) {
        return false;
    }
    if constexpr (isOneOf<W, libsumo::TraCIPosition, libsumo::TraCIRoadPosition, libsumo::TraCIColor, libsumo::TraCIStage>) {
        converted = val(*cast);
    } else {
        converted = toJs(cast->value);
    }
    return true;
}

/// @brief a single subscription result, its type is only known at runtime
val resultToJs(const std::shared_ptr<libsumo::TraCIResult>& result) {
    if (result == nullptr) {
        return val::null();
    }
    // libsumo stores the [id, dist] pair of a leader or follower subscription as a road position
    // without lane, it becomes {id, dist} like the result of Vehicle.getLeader
    const std::shared_ptr<libsumo::TraCIRoadPosition> roadPos = std::dynamic_pointer_cast<libsumo::TraCIRoadPosition>(result);
    if (roadPos != nullptr && roadPos->laneIndex == libsumo::INVALID_INT_VALUE) {
        return val(JsNeighbor{roadPos->edgeID, roadPos->pos});
    }
    val converted;
    if (convertResult<libsumo::TraCIDouble>(result, converted)
            || convertResult<libsumo::TraCIInt>(result, converted)
            || convertResult<libsumo::TraCIString>(result, converted)
            || convertResult<libsumo::TraCIStringList>(result, converted)
            || convertResult<libsumo::TraCIDoubleList>(result, converted)
            || convertResult<libsumo::TraCIIntList>(result, converted)
            || convertResult<libsumo::TraCIPosition>(result, converted)
            || convertResult<libsumo::TraCIRoadPosition>(result, converted)
            || convertResult<libsumo::TraCIColor>(result, converted)
            || convertResult<libsumo::TraCIPositionVector>(result, converted)
            || convertResult<libsumo::TraCIStringDoublePairList>(result, converted)
            || convertResult<libsumo::TraCILogicVectorWrapped>(result, converted)
            || convertResult<libsumo::TraCILinkVectorVectorWrapped>(result, converted)
            || convertResult<libsumo::TraCIConnectionVectorWrapped>(result, converted)
            || convertResult<libsumo::TraCIVehicleDataVectorWrapped>(result, converted)
            || convertResult<libsumo::TraCINextTLSDataVectorWrapped>(result, converted)
            || convertResult<libsumo::TraCINextStopDataVectorWrapped>(result, converted)
            || convertResult<libsumo::TraCIBestLanesDataVectorWrapped>(result, converted)
            || convertResult<libsumo::TraCIStage>(result, converted)
            || convertResult<libsumo::TraCIReservationVectorWrapped>(result, converted)
            || convertResult<libsumo::TraCICollisionVectorWrapped>(result, converted)
            || convertResult<libsumo::TraCISignalConstraintVectorWrapped>(result, converted)
            || convertResult<libsumo::TraCIJunctionFoeVectorWrapped>(result, converted)) {
        return converted;
    }
    return val(result->getString());
}


// ===========================================================================
// JavaScript arguments to C++ values
// ===========================================================================
std::vector<std::string>
toStringVector(const val& array) {
    return emscripten::vecFromJSArray<std::string>(array);
}

libsumo::TraCIPositionVector
toPositionVector(const val& array) {
    libsumo::TraCIPositionVector shape;
    shape.value = emscripten::vecFromJSArray<libsumo::TraCIPosition>(array);
    return shape;
}

libsumo::TraCIStringDoublePairList
toPairList(std::initializer_list<std::pair<std::string, double> > items) {
    libsumo::TraCIStringDoublePairList list;
    list.value.assign(items);
    return list;
}

/** @brief the parameters of a subscription (e.g. the distance for a leader subscription)
 *
 * Accepts the same forms as the Python binding: a number (double), a string, or
 * an Array giving the TraCI type first, e.g. ["i", 3] or ["tru", ["edge", 10, 0]].
 */
libsumo::TraCIResults
toResults(const val& parameters) {
    libsumo::TraCIResults results;
    if (parameters.isUndefined() || parameters.isNull()) {
        return results;
    }
    for (const std::string& key : toStringVector(val::global("Object").call<val>("keys", parameters))) {
        const int variable = std::stoi(key);
        const val value = parameters[key];
        const std::string type = value.typeOf().as<std::string>();
        if (type == "number") {
            results[variable] = std::make_shared<libsumo::TraCIDouble>(value.as<double>());
        } else if (type == "string") {
            results[variable] = std::make_shared<libsumo::TraCIString>(value.as<std::string>());
        } else if (val::global("Array").call<bool>("isArray", value) && value["length"].as<int>() >= 2) {
            const std::string format = value[0].as<std::string>();
            if (format == "i") {
                results[variable] = std::make_shared<libsumo::TraCIInt>(value[1].as<int>());
            } else if (format == "b") {
                results[variable] = std::make_shared<libsumo::TraCIInt>(value[1].as<int>(), libsumo::TYPE_BYTE);
            } else if (format == "B") {
                results[variable] = std::make_shared<libsumo::TraCIInt>(value[1].as<int>(), libsumo::TYPE_UBYTE);
            } else if (format == "d") {
                results[variable] = std::make_shared<libsumo::TraCIDouble>(value[1].as<double>());
            } else if (format == "s") {
                results[variable] = std::make_shared<libsumo::TraCIString>(value[1].as<std::string>());
            } else if (format == "tru") {
                const val roadPos = value[2];
                results[variable] = std::make_shared<libsumo::TraCIRoadPosition>(
                                        roadPos[0].as<std::string>(), roadPos[1].as<double>(), roadPos[2].as<int>());
            } else if (format == "tou") {
                libsumo::TraCIPosition pos;
                pos.x = value[2][0].as<double>();
                pos.y = value[2][1].as<double>();
                results[variable] = std::make_shared<libsumo::TraCIPosition>(pos);
            } else if (format == "tisb") {
                results[variable] = std::make_shared<libsumo::TraCIStringDoublePairList>(toPairList({
                    {value[3].as<std::string>(), value[2].as<double>()}, {"", value[4].as<double>()}
                }));
            } else if (format == "tds") {
                results[variable] = std::make_shared<libsumo::TraCIStringDoublePairList>(toPairList({
                    {value[3].as<std::string>(), value[2].as<double>()}
                }));
            } else if (format == "tdddds") {
                results[variable] = std::make_shared<libsumo::TraCIStringDoublePairList>(toPairList({
                    {"", value[2].as<double>()}, {"", value[3].as<double>()}, {"", value[4].as<double>()},
                    {value[6].as<std::string>(), value[5].as<double>()}
                }));
            } else if (format == "tddds") {
                results[variable] = std::make_shared<libsumo::TraCIStringDoublePairList>(toPairList({
                    {"", value[2].as<double>()}, {"", value[3].as<double>()}, {value[5].as<std::string>(), value[4].as<double>()}
                }));
            } else if (format == "tdd") {
                results[variable] = std::make_shared<libsumo::TraCIStringDoublePairList>(toPairList({
                    {"", value[2].as<double>()}, {"", value[3].as<double>()}
                }));
            } else {
                throw libsumo::TraCIException("Unknown parameter format '" + format + "' for variable " + key + ".");
            }
        } else {
            throw libsumo::TraCIException("Unknown parameter format for variable " + key + ".");
        }
    }
    return results;
}

/// @brief the JavaScript type embind passes for a C++ parameter and its conversion
template <typename A, typename D = std::remove_cv_t<std::remove_reference_t<A> > >
struct JsArg {
    using type = A;
    static A from(A value) {
        return value;
    }
};

template <typename A, typename E>
struct JsArg<A, std::vector<E> > {
    using type = const val&;
    static std::vector<E> from(const val& value) {
        return emscripten::vecFromJSArray<E>(value);
    }
};

template <typename A>
struct JsArg<A, char> {
    using type = int;
    static char from(int value) {
        return (char)value;
    }
};

template <typename A>
struct JsArg<A, libsumo::TraCIPositionVector> {
    using type = const val&;
    static libsumo::TraCIPositionVector from(const val& value) {
        return toPositionVector(value);
    }
};

template <typename A>
struct JsArg<A, libsumo::TraCIResults> {
    using type = const val&;
    static libsumo::TraCIResults from(const val& value) {
        return toResults(value);
    }
};


// ===========================================================================
// the wrapper around every bound function
// ===========================================================================
/** @brief Wraps a libsumo function for embind.
 *
 * Converts the arguments and the result (see JsArg and toJs) and catches C++
 * exceptions, which are reported to JavaScript (see recordCurrentError); the
 * value returned in that case is never seen by the caller.
 */
template <auto F> struct Guard;

template <typename R, typename... A, R(*F)(A...)>
struct Guard<F> {
    using Result = std::remove_cv_t<std::remove_reference_t<R> >;
    using Out = std::conditional_t<std::is_void_v<R>, void, std::conditional_t<isDirect<Result>, Result, val> >;

    static Out call(typename JsArg<A>::type... args) {
        try {
            if constexpr (std::is_void_v<R>) {
                F(JsArg<A>::from(args)...);
            } else if constexpr (isDirect<Result>) {
                return F(JsArg<A>::from(args)...);
            } else {
                return toJs(F(JsArg<A>::from(args)...));
            }
        } catch (...) {
            recordCurrentError();
            if constexpr (std::is_void_v<R>) {
                return;
            } else if constexpr (isDirect<Result>) {
                return Result{};
            } else {
                return val::undefined();
            }
        }
    }
};


// ===========================================================================
// accessors for the value object members embind cannot map by itself
// ===========================================================================
val stageGetEdges(const libsumo::TraCIStage& stage) {
    return toJs(stage.edges);
}

void stageSetEdges(libsumo::TraCIStage& stage, val edges) {
    stage.edges = toStringVector(edges);
}

val phaseGetNext(const libsumo::TraCIPhase& phase) {
    return toJs(phase.next);
}

void phaseSetNext(libsumo::TraCIPhase& phase, val next) {
    phase.next = emscripten::vecFromJSArray<int>(next);
}

val bestLanesGetContinuationLanes(const libsumo::TraCIBestLanesData& data) {
    return toJs(data.continuationLanes);
}

void bestLanesSetContinuationLanes(libsumo::TraCIBestLanesData& data, val lanes) {
    data.continuationLanes = toStringVector(lanes);
}

// the signal state of a single link is a char, which JavaScript has no type for
std::string nextTLSGetState(const libsumo::TraCINextTLSData& data) {
    return std::string(1, data.state);
}

void nextTLSSetState(libsumo::TraCINextTLSData& data, const std::string& state) {
    data.state = state.empty() ? ' ' : state[0];
}

val logicGetPhases(const libsumo::TraCILogic& logic) {
    return toJs(logic.phases);
}

void logicSetPhases(libsumo::TraCILogic& logic, val phases) {
    logic.phases.clear();
    for (const libsumo::TraCIPhase& phase : emscripten::vecFromJSArray<libsumo::TraCIPhase>(phases)) {
        logic.phases.push_back(std::make_shared<libsumo::TraCIPhase>(phase));
    }
}

std::map<std::string, std::string> toStringMap(const val& object) {
    std::map<std::string, std::string> result;
    for (const std::string& key : toStringVector(val::global("Object").call<val>("keys", object))) {
        result[key] = object[key].as<std::string>();
    }
    return result;
}

val logicGetSubParameter(const libsumo::TraCILogic& logic) {
    return toJs(logic.subParameter);
}

void logicSetSubParameter(libsumo::TraCILogic& logic, val subParameter) {
    logic.subParameter = toStringMap(subParameter);
}

val reservationGetPersons(const libsumo::TraCIReservation& reservation) {
    return toJs(reservation.persons);
}

void reservationSetPersons(libsumo::TraCIReservation& reservation, val persons) {
    reservation.persons = toStringVector(persons);
}

val constraintGetParam(const libsumo::TraCISignalConstraint& constraint) {
    return toJs(constraint.param);
}

void constraintSetParam(libsumo::TraCISignalConstraint& constraint, val param) {
    constraint.param = toStringMap(param);
}


// ===========================================================================
// functions with a JavaScript interface of their own
// ===========================================================================
// see OVERRIDES in tools/build_config/libsumoWasmBindings.py
/// @brief loads, reporting the errors SUMO printed on the way instead of only "Process Error"
void simulationLoad(const std::vector<std::string>& args) {
    OutputDevice_String errors;
    MsgHandler::getErrorInstance()->addRetriever(&errors);
    try {
        libsumo::Simulation::load(args);
    } catch (const std::exception& e) {
        MsgHandler::getErrorInstance()->removeRetriever(&errors);
        std::string details = errors.getString();
        while (!details.empty() && (details.back() == '\n' || details.back() == '\r')) {
            details.pop_back();
        }
        throw libsumo::TraCIException(details.empty() ? e.what() : std::string(e.what()) + ": " + details);
    }
    MsgHandler::getErrorInstance()->removeRetriever(&errors);
}

/// @brief an object instead of the [apiVersion, softwareVersion] pair
JsVersion simulationGetVersion() {
    std::pair<int, std::string> version = libsumo::Simulation::getVersion();
    return JsVersion{version.first, std::move(version.second)};
}

/// @brief an object {id, dist} instead of the [id, dist] pair, like in earlier versions of this binding
JsNeighbor vehicleGetLeader(const std::string& vehID, double dist) {
    std::pair<std::string, double> leader = libsumo::Vehicle::getLeader(vehID, dist);
    return JsNeighbor{std::move(leader.first), leader.second};
}

JsNeighbor vehicleGetFollower(const std::string& vehID, double dist) {
    std::pair<std::string, double> follower = libsumo::Vehicle::getFollower(vehID, dist);
    return JsNeighbor{std::move(follower.first), follower.second};
}

}  // namespace


// ===========================================================================
// bindings
// ===========================================================================
EMSCRIPTEN_BINDINGS(libsumo_types) {
    emscripten::value_object<libsumo::TraCIPosition>("Position")
    .field("x", &libsumo::TraCIPosition::x)
    .field("y", &libsumo::TraCIPosition::y)
    .field("z", &libsumo::TraCIPosition::z);

    emscripten::value_object<libsumo::TraCIRoadPosition>("RoadPosition")
    .field("edgeID", &libsumo::TraCIRoadPosition::edgeID)
    .field("pos", &libsumo::TraCIRoadPosition::pos)
    .field("laneIndex", &libsumo::TraCIRoadPosition::laneIndex);

    emscripten::value_object<libsumo::TraCIColor>("Color")
    .field("r", &libsumo::TraCIColor::r)
    .field("g", &libsumo::TraCIColor::g)
    .field("b", &libsumo::TraCIColor::b)
    .field("a", &libsumo::TraCIColor::a);

    emscripten::value_object<libsumo::TraCILink>("Link")
    .field("fromLane", &libsumo::TraCILink::fromLane)
    .field("viaLane", &libsumo::TraCILink::viaLane)
    .field("toLane", &libsumo::TraCILink::toLane);

    emscripten::value_object<libsumo::TraCIConnection>("Connection")
    .field("approachedLane", &libsumo::TraCIConnection::approachedLane)
    .field("hasPrio", &libsumo::TraCIConnection::hasPrio)
    .field("isOpen", &libsumo::TraCIConnection::isOpen)
    .field("hasFoe", &libsumo::TraCIConnection::hasFoe)
    .field("approachedInternal", &libsumo::TraCIConnection::approachedInternal)
    .field("state", &libsumo::TraCIConnection::state)
    .field("direction", &libsumo::TraCIConnection::direction)
    .field("length", &libsumo::TraCIConnection::length);

    emscripten::value_object<libsumo::TraCIVehicleData>("VehicleData")
    .field("id", &libsumo::TraCIVehicleData::id)
    .field("length", &libsumo::TraCIVehicleData::length)
    .field("entryTime", &libsumo::TraCIVehicleData::entryTime)
    .field("leaveTime", &libsumo::TraCIVehicleData::leaveTime)
    .field("typeID", &libsumo::TraCIVehicleData::typeID);

    emscripten::value_object<JsNeighbor>("Neighbor")
    .field("id", &JsNeighbor::id)
    .field("dist", &JsNeighbor::dist);

    emscripten::value_object<libsumo::TraCINextTLSData>("NextTLS")
    .field("id", &libsumo::TraCINextTLSData::id)
    .field("tlIndex", &libsumo::TraCINextTLSData::tlIndex)
    .field("dist", &libsumo::TraCINextTLSData::dist)
    .field("state", &nextTLSGetState, &nextTLSSetState);

    emscripten::value_object<JsVersion>("Version")
    .field("apiVersion", &JsVersion::apiVersion)
    .field("softwareVersion", &JsVersion::softwareVersion);

    emscripten::value_object<libsumo::TraCINextStopData>("StopData")
    .field("lane", &libsumo::TraCINextStopData::lane)
    .field("startPos", &libsumo::TraCINextStopData::startPos)
    .field("endPos", &libsumo::TraCINextStopData::endPos)
    .field("stoppingPlaceID", &libsumo::TraCINextStopData::stoppingPlaceID)
    .field("stopFlags", &libsumo::TraCINextStopData::stopFlags)
    .field("duration", &libsumo::TraCINextStopData::duration)
    .field("until", &libsumo::TraCINextStopData::until)
    .field("intendedArrival", &libsumo::TraCINextStopData::intendedArrival)
    .field("arrival", &libsumo::TraCINextStopData::arrival)
    .field("depart", &libsumo::TraCINextStopData::depart)
    .field("split", &libsumo::TraCINextStopData::split)
    .field("join", &libsumo::TraCINextStopData::join)
    .field("actType", &libsumo::TraCINextStopData::actType)
    .field("tripId", &libsumo::TraCINextStopData::tripId)
    .field("line", &libsumo::TraCINextStopData::line)
    .field("speed", &libsumo::TraCINextStopData::speed);

    emscripten::value_object<libsumo::TraCICollision>("Collision")
    .field("collider", &libsumo::TraCICollision::collider)
    .field("victim", &libsumo::TraCICollision::victim)
    .field("colliderType", &libsumo::TraCICollision::colliderType)
    .field("victimType", &libsumo::TraCICollision::victimType)
    .field("colliderSpeed", &libsumo::TraCICollision::colliderSpeed)
    .field("victimSpeed", &libsumo::TraCICollision::victimSpeed)
    .field("type", &libsumo::TraCICollision::type)
    .field("lane", &libsumo::TraCICollision::lane)
    .field("pos", &libsumo::TraCICollision::pos);

    emscripten::value_object<libsumo::TraCIJunctionFoe>("JunctionFoe")
    .field("foeId", &libsumo::TraCIJunctionFoe::foeId)
    .field("egoDist", &libsumo::TraCIJunctionFoe::egoDist)
    .field("foeDist", &libsumo::TraCIJunctionFoe::foeDist)
    .field("egoExitDist", &libsumo::TraCIJunctionFoe::egoExitDist)
    .field("foeExitDist", &libsumo::TraCIJunctionFoe::foeExitDist)
    .field("egoLane", &libsumo::TraCIJunctionFoe::egoLane)
    .field("foeLane", &libsumo::TraCIJunctionFoe::foeLane)
    .field("egoResponse", &libsumo::TraCIJunctionFoe::egoResponse)
    .field("foeResponse", &libsumo::TraCIJunctionFoe::foeResponse);
}


EMSCRIPTEN_BINDINGS(libsumo_composite_types) {
    emscripten::value_object<libsumo::TraCIStage>("Stage")
    .field("type", &libsumo::TraCIStage::type)
    .field("vType", &libsumo::TraCIStage::vType)
    .field("line", &libsumo::TraCIStage::line)
    .field("destStop", &libsumo::TraCIStage::destStop)
    .field("edges", &stageGetEdges, &stageSetEdges)
    .field("travelTime", &libsumo::TraCIStage::travelTime)
    .field("cost", &libsumo::TraCIStage::cost)
    .field("length", &libsumo::TraCIStage::length)
    .field("intended", &libsumo::TraCIStage::intended)
    .field("depart", &libsumo::TraCIStage::depart)
    .field("departPos", &libsumo::TraCIStage::departPos)
    .field("arrivalPos", &libsumo::TraCIStage::arrivalPos)
    .field("description", &libsumo::TraCIStage::description);

    emscripten::value_object<libsumo::TraCIPhase>("Phase")
    .field("duration", &libsumo::TraCIPhase::duration)
    .field("state", &libsumo::TraCIPhase::state)
    .field("minDur", &libsumo::TraCIPhase::minDur)
    .field("maxDur", &libsumo::TraCIPhase::maxDur)
    .field("next", &phaseGetNext, &phaseSetNext)
    .field("name", &libsumo::TraCIPhase::name)
    .field("earlyTarget", &libsumo::TraCIPhase::earlyTarget);

    emscripten::value_object<libsumo::TraCILogic>("Logic")
    .field("programID", &libsumo::TraCILogic::programID)
    .field("type", &libsumo::TraCILogic::type)
    .field("currentPhaseIndex", &libsumo::TraCILogic::currentPhaseIndex)
    .field("phases", &logicGetPhases, &logicSetPhases)
    .field("subParameter", &logicGetSubParameter, &logicSetSubParameter);

    emscripten::value_object<libsumo::TraCIBestLanesData>("BestLanesData")
    .field("laneID", &libsumo::TraCIBestLanesData::laneID)
    .field("length", &libsumo::TraCIBestLanesData::length)
    .field("occupation", &libsumo::TraCIBestLanesData::occupation)
    .field("bestLaneOffset", &libsumo::TraCIBestLanesData::bestLaneOffset)
    .field("allowsContinuation", &libsumo::TraCIBestLanesData::allowsContinuation)
    .field("continuationLanes", &bestLanesGetContinuationLanes, &bestLanesSetContinuationLanes);

    emscripten::value_object<libsumo::TraCIReservation>("Reservation")
    .field("id", &libsumo::TraCIReservation::id)
    .field("persons", &reservationGetPersons, &reservationSetPersons)
    .field("group", &libsumo::TraCIReservation::group)
    .field("fromEdge", &libsumo::TraCIReservation::fromEdge)
    .field("toEdge", &libsumo::TraCIReservation::toEdge)
    .field("departPos", &libsumo::TraCIReservation::departPos)
    .field("arrivalPos", &libsumo::TraCIReservation::arrivalPos)
    .field("depart", &libsumo::TraCIReservation::depart)
    .field("reservationTime", &libsumo::TraCIReservation::reservationTime)
    .field("state", &libsumo::TraCIReservation::state);

    emscripten::value_object<libsumo::TraCISignalConstraint>("SignalConstraint")
    .field("signalId", &libsumo::TraCISignalConstraint::signalId)
    .field("tripId", &libsumo::TraCISignalConstraint::tripId)
    .field("foeId", &libsumo::TraCISignalConstraint::foeId)
    .field("foeSignal", &libsumo::TraCISignalConstraint::foeSignal)
    .field("limit", &libsumo::TraCISignalConstraint::limit)
    .field("type", &libsumo::TraCISignalConstraint::type)
    .field("mustWait", &libsumo::TraCISignalConstraint::mustWait)
    .field("active", &libsumo::TraCISignalConstraint::active)
    .field("param", &constraintGetParam, &constraintSetParam);
}


// the domains, generated from the libsumo headers by tools/build_config/libsumoWasmBindings.py
#include "libsumo_wasm_bindings.h"


/****************************************************************************/
