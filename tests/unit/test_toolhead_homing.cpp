// Copyright (C) 2025-2026 356C LLC
// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui_update_queue.h"

#include "../test_helpers/printer_state_test_access.h"
#include "ams_backend_afc.h"
#include "app_globals.h"
#include "async_lifetime_guard.h"
#include "lvgl_test_fixture.h"
#include "moonraker_api.h"
#include "moonraker_client_mock.h"
#include "moonraker_error.h"
#include "printer_state.h"
#include "toolhead_homing.h"

#include <chrono>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#include "../catch_amalgamated.hpp"

TEST_CASE_METHOD(LVGLTestFixture, "toolhead_is_homed reads the live homed_axes subject",
                 "[homing][toolhead]") {
    helix::PrinterState ps;
    ps.init_subjects(true);
    const std::string axes = GENERATE("", "xy", "z", "xyz", "zyx");
    CAPTURE(axes);
    lv_subject_copy_string(ps.motion_state().get_homed_axes_subject(), axes.c_str());
    CHECK(helix::toolhead_is_homed(ps) == (axes.size() == 3));
}

TEST_CASE_METHOD(LVGLTestFixture, "axis_is_homed reads each axis independently",
                 "[homing][toolhead]") {
    helix::PrinterState ps;
    ps.init_subjects(false);
    const std::string axes = GENERATE("", "x", "y", "xy", "xyz");
    CAPTURE(axes);
    lv_subject_copy_string(ps.motion_state().get_homed_axes_subject(), axes.c_str());
    CHECK(helix::axis_is_homed(ps, helix::Axis::X) == (axes.find('x') != std::string::npos));
    CHECK(helix::axis_is_homed(ps, helix::Axis::Y) == (axes.find('y') != std::string::npos));
    CHECK(helix::axis_is_homed(ps, helix::Axis::Z) == (axes.find('z') != std::string::npos));
    CHECK(helix::toolhead_is_homed(ps) == (axes == "xyz"));
}

namespace {
struct HomingFixture : LVGLTestFixture {
    helix::PrinterState& state = get_printer_state();
    helix::AsyncLifetimeGuard guard;
    bool ran = false;
    std::optional<MoonrakerErrorType> error;

    HomingFixture() {
        state.init_subjects(false);
        state.set_klippy_state_sync(helix::KlippyState::READY);
        lv_subject_set_int(state.print_state().get_print_state_enum_subject(),
                           static_cast<int>(helix::PrintJobState::STANDBY));
        lv_subject_copy_string(state.motion_state().get_homed_axes_subject(), "xyz");
    }
};

struct HomingClientFixture : HomingFixture {
    MoonrakerClientMock client{MoonrakerClientMock::PrinterType::VORON_24};
    std::unique_ptr<MoonrakerAPI> api;
    helix::ui::UpdateQueue& queue = helix::ui::UpdateQueue::instance();

    HomingClientFixture() {
        lv_subject_copy_string(state.motion_state().get_homed_axes_subject(), "");
        client.connect("ws://mock/websocket", [] {}, [] {});
        api = std::make_unique<MoonrakerAPI>(client, state);
        client.clear_gcode_script_history();
    }
    ~HomingClientFixture() override {
        guard.invalidate();
        client.stop_temperature_simulation();
        client.disconnect();
    }
};
} // namespace

TEST_CASE_METHOD(HomingFixture, "free ensure_homed_then runs then() synchronously when homed",
                 "[homing][toolhead]") {
    helix::ensure_homed_then(
        nullptr, guard, [this] { ran = true; },
        [this](const MoonrakerError& err) { error = err.type; });
    CHECK(ran);
    CHECK_FALSE(error);
}

TEST_CASE_METHOD(HomingFixture,
                 "free ensure_homed_then does not run then() synchronously when not homed",
                 "[homing][toolhead]") {
    lv_subject_copy_string(state.motion_state().get_homed_axes_subject(), "");
    helix::ensure_homed_then(nullptr, guard, [this] { ran = true; }, nullptr);
    CHECK_FALSE(ran);
}

TEST_CASE_METHOD(HomingFixture,
                 "ensure_homed_then with HomingPolicy::Always homes an already-homed toolhead",
                 "[homing][toolhead]") {
    helix::ensure_homed_then(
        nullptr, guard, [this] { ran = true; },
        [this](const MoonrakerError& err) { error = err.type; }, helix::HomingPolicy::Always);
    CHECK_FALSE(ran);
    CHECK(error == MoonrakerErrorType::CONNECTION_LOST);
}

TEST_CASE_METHOD(HomingClientFixture, "AFC dispatch requires confirmed homing and a valid request",
                 "[homing][toolhead][afc]") {
    helix::AmsBackendAfc afc(api.get(), &client);
    bool valid = true;
    REQUIRE(afc.ensure_homed_then(
                   "T1", nullptr, nullptr, 10000, false, true, false,
                   [this](const MoonrakerError& e) { error = e.type; }, false,
                   [&valid] { return valid; })
                .success());
    std::vector<std::string> expected{"G28"};
    SECTION("partial home") {
        client.set_object_status("toolhead", {{"homed_axes", "xy"}});
    }
    SECTION("request cancelled while homing") {
        valid = false;
    }
    SECTION("confirmed") {
        expected.emplace_back("T1");
    }
    queue.drain();
    queue.drain();
    CHECK(client.gcode_script_history() == expected);
    CHECK(error.has_value() == (valid && expected.size() == 1));
}

TEST_CASE_METHOD(HomingClientFixture, "G28 must confirm XYZ in the original session before moving",
                 "[homing][toolhead]") {
    // Always forces a fresh home despite a stale subscription claiming all axes.
    lv_subject_copy_string(state.motion_state().get_homed_axes_subject(), "xyz");
    const char* query = "printer.objects.query";
    const int before = client.call_count(query);
    helix::ensure_homed_then(
        api.get(), guard, [this] { client.gcode_script("G1 X5"); },
        [this](const MoonrakerError& err) { error = err.type; }, helix::HomingPolicy::Always);
    const std::vector<std::string> home_only{"G28"};
    REQUIRE(client.gcode_script_history() == home_only);
    std::optional<MoonrakerErrorType> expected = MoonrakerErrorType::CONNECTION_LOST;
    SECTION("G28 acknowledged but the printer reports missing or malformed axes") {
        const auto axes = GENERATE(json("xy"), json(""), json(1), json(nullptr));
        CAPTURE(axes);
        client.set_object_status("toolhead", {{"homed_axes", axes}});
        expected = MoonrakerErrorType::VALIDATION_ERROR;
    }
    SECTION("query timed out") {
        client.fail_next(query, MoonrakerError::timeout(query, 1000));
        expected = MoonrakerErrorType::TIMEOUT;
    }
    SECTION("API died with a reply queued") {
        const bool after_query = GENERATE(false, true);
        if (after_query)
            queue.drain();
        api.reset();
        queue.drain();
        CHECK(client.call_count(query) == before + int(after_query));
    }
    SECTION("connection dropped with the query result queued") {
        queue.drain();
        client.disconnect();
    }
    SECTION("the reply belongs to an earlier session") {
        queue.drain();
        state.network_state().reset_klippy_state_freshness();
    }
    SECTION("caller went away with the query result queued") {
        queue.drain();
        guard.invalidate();
        expected.reset();
    }
    SECTION("only a confirmed home releases the move") {
        queue.drain();
        CHECK(client.gcode_script_history() == home_only);
        CHECK(client.call_count(query) == before + 1);
        queue.drain();
        CHECK(client.gcode_script_history() == std::vector<std::string>{"G28", "G1 X5"});
        CHECK_FALSE(error);
        return;
    }
    queue.drain();
    queue.drain();
    CHECK(client.gcode_script_history() == home_only);
    CHECK(error == expected);
}

TEST_CASE_METHOD(HomingClientFixture,
                 "ensure_homed_then's continuation is not refused as someone else's busy",
                 "[homing][toolhead][busy_guard]") {
    std::optional<bool> refused_as_external;
    auto check_busy = [&] { refused_as_external = state.is_external_blocking_operation_active(); };
    helix::ensure_homed_then(api.get(), guard, check_busy, nullptr);
    // The homing macro still holds idle_timeout "Printing" past SETTLE at the ack.
    lv_subject_set_int(state.calibration_state().get_idle_timeout_printing_subject(), 1);
    state.calibration_state().idle_timeout_busy().set_printing(true);
    std::this_thread::sleep_for(helix::IdleTimeoutBusy::kSettle + std::chrono::milliseconds(100));
    REQUIRE(state.is_blocking_operation_active());
    queue.drain();
    queue.drain();
    REQUIRE(refused_as_external.has_value());
    CHECK_FALSE(*refused_as_external);
    PrinterStateTestAccess::set_sustained_idle_timeout_printing(state, false);
}

TEST_CASE_METHOD(HomingClientFixture,
                 "ensure_homed_then's G28 ack adopts no episode that begins after it",
                 "[homing][toolhead][busy_guard]") {
    helix::ensure_homed_then(api.get(), guard, [this] { ran = true; }, nullptr);
    std::this_thread::sleep_for(helix::BusyEpisodeOwner::kGraceWindow +
                                std::chrono::milliseconds(100));
    queue.drain();
    queue.drain();
    REQUIRE(ran);
    const auto external = helix::BusyEpisodeOwner::clock::now() + std::chrono::milliseconds(100);
    CHECK_FALSE(state.app_motion_activity().owns_busy_episode(external,
                                                              external + std::chrono::seconds(1)));
}
