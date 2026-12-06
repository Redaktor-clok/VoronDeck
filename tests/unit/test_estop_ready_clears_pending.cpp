// Copyright (C) 2026 356C LLC
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ui_emergency_stop.h"
#include "ui_update_queue.h"

#include "../lvgl_ui_test_fixture.h"
#include "../test_helpers/emergency_stop_test_access.h"
#include "moonraker_api.h"
#include "printer_state.h"

#include <lvgl.h>

#include "../catch_amalgamated.hpp"

namespace {
using Access = EmergencyStopOverlayTestAccess;
} // namespace

TEST_CASE_METHOD(LVGLUITestFixture, "Recovery reports the fault still present after a restart",
                 "[recovery][suppress][1345]") {
    auto& estop = EmergencyStopOverlay::instance();
    Access::reset_recovery_reason(estop);
    Access::reset_suppression(estop);
    Access::reset_pending_recovery_reason(estop);
    Access::set_restart_in_progress(estop, false);
    estop.init(state(), api());
    estop.create();

    auto advance = [&](uint32_t ms) {
        process_lvgl(ms);
        helix::ui::UpdateQueue::instance().drain();
    };
    auto report = [&](helix::KlippyState value) {
        state().set_klippy_state_sync(value);
        advance(20);
    };
    auto hold_shutdown = [&]() {
        estop.show_recovery_for(RecoveryReason::SHUTDOWN);
        helix::ui::UpdateQueue::instance().drain();
        REQUIRE(Access::pending_recovery_reason(estop) == RecoveryReason::SHUTDOWN);
        REQUIRE(Access::recovery_reason(estop) == RecoveryReason::NONE);
        REQUIRE(Access::recheck_timer_armed(estop));
    };

    // Burn the observer's initial sample before arming either restart window.
    report(helix::KlippyState::STARTUP);
    RecoveryReason expected = RecoveryReason::NONE;
    SECTION("ready clears the shutdown that SAVE_CONFIG was holding") {
        estop.suppress_recovery_dialog(1000);
        hold_shutdown();
        report(helix::KlippyState::READY);
        REQUIRE(Access::pending_recovery_reason(estop) == RecoveryReason::NONE);
        advance(1500);
    }
    SECTION("without READY the same shutdown surfaces when suppression ends") {
        estop.suppress_recovery_dialog(1000);
        hold_shutdown();
        advance(1500);
        expected = RecoveryReason::SHUTDOWN;
    }
    SECTION("a shutdown during Restart Klipper surfaces without another edge") {
        Access::set_restart_in_progress(estop, true);
        hold_shutdown();
        lv_tick_inc(helix::recovery_suppression::kRestartFlagTimeout + 1);
        advance(50);
        expected = RecoveryReason::SHUTDOWN;
    }
    SECTION("ERROR ends a restart even when its STARTUP was never delivered") {
        Access::set_restart_in_progress(estop, true);
        hold_shutdown();
        report(helix::KlippyState::ERROR);
        CHECK_FALSE(estop.is_expected_restart());
        expected = RecoveryReason::ERROR;
    }
    SECTION("a held shutdown is reported as the currently reported error") {
        estop.suppress_recovery_dialog(1000);
        report(helix::KlippyState::ERROR);
        hold_shutdown();
        advance(1500);
        expected = RecoveryReason::ERROR;
    }
    CHECK(Access::recovery_reason(estop) == expected);
    auto* card = lv_obj_find_by_name(lv_screen_active(), "klipper_recovery_card");
    CHECK((card != nullptr) == (expected != RecoveryReason::NONE));

    estop.deinit_subjects();
    Access::set_restart_in_progress(estop, false);
    Access::reset_recovery_reason(estop);
    Access::reset_suppression(estop);
    Access::reset_pending_recovery_reason(estop);
    helix::ui::UpdateQueue::instance().drain();
}
