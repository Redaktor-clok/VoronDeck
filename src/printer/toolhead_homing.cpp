// SPDX-License-Identifier: GPL-3.0-or-later
#include "toolhead_homing.h"

#include "app_globals.h"
#include "async_lifetime_guard.h"
#include "i_moonraker_api.h"
#include "i_moonraker_client.h"
#include "json_utils.h"
#include "moonraker_error.h"
#include "printer_state.h"

#include <spdlog/spdlog.h>

#include <string>
#include <string_view>

namespace helix {

namespace {

bool all_axes_homed(std::string_view axes) {
    return axes.find('x') != std::string_view::npos && axes.find('y') != std::string_view::npos &&
           axes.find('z') != std::string_view::npos;
}

bool query_confirms_homing(const json& response) {
    const auto* result = json_util::find_member(response, "result");
    const auto* status = result ? json_util::find_member(*result, "status") : nullptr;
    const auto* toolhead = status ? json_util::find_member(*status, "toolhead") : nullptr;
    return toolhead && all_axes_homed(json_util::safe_string(*toolhead, "homed_axes"));
}

} // namespace

bool toolhead_is_homed(const PrinterState& ps) {
    // get_homed_axes_subject() is non-const (it mirrors PrinterState's other
    // subject accessors, none of which are const), but this call only reads
    // the subject's string value and never mutates it, so the const_cast is
    // safe here despite @p ps being a const reference.
    //
    // Klipper reports homed_axes as a subset of "xyz". Anything short of all
    // three is not homed for our purposes: every caller needs full XYZ before
    // it can move the toolhead safely.
    const char* axes = lv_subject_get_string(
        const_cast<PrinterState&>(ps).motion_state().get_homed_axes_subject());
    return axes && all_axes_homed(axes);
}

bool axis_is_homed(const PrinterState& ps, Axis axis) {
    // Same const_cast as toolhead_is_homed() directly above: the subject
    // accessors are all non-const, but this only reads the string value.
    const char* axes = lv_subject_get_string(
        const_cast<PrinterState&>(ps).motion_state().get_homed_axes_subject());
    if (axes == nullptr) {
        return false;
    }
    const char c = (axis == Axis::X) ? 'x' : (axis == Axis::Y) ? 'y' : 'z';
    return std::string(axes).find(c) != std::string::npos;
}

void ensure_homed_then(IMoonrakerAPI* api, AsyncLifetimeGuard& guard,
                       helix::SharedCallback<void()> then,
                       helix::SharedCallback<void(const MoonrakerError&)> on_error,
                       HomingPolicy policy, std::optional<bool> caller_surfaces_errors) {
    if (policy == HomingPolicy::IfNeeded && toolhead_is_homed(get_printer_state())) {
        spdlog::debug("[ensure_homed_then] Already homed, proceeding");
        if (then) {
            then();
        }
        return;
    }

    if (!api) {
        spdlog::error(
            "[ensure_homed_then] Homing needed and no IMoonrakerAPI available — cannot send G28");
        if (on_error) {
            MoonrakerError err;
            err.type = MoonrakerErrorType::CONNECTION_LOST;
            err.message = "IMoonrakerAPI unavailable";
            on_error(err);
        }
        return;
    }

    spdlog::info("[ensure_homed_then] {}, sending G28",
                 policy == HomingPolicy::Always ? "Homing required" : "Not fully homed");

    // The logging wrapper alone must not silence Klipper's `!!` broadcast.
    const bool caller_surfaces = caller_surfaces_errors.value_or(on_error != nullptr);

    const auto failed = [on_error](const MoonrakerError& err) {
        spdlog::warn("[ensure_homed_then] Homing failed: {}", err.message);
        if (on_error) {
            on_error(err);
        }
    };
    // Either reply may already be queued when the API is replaced or the socket reconnects.
    // Check on the main thread before touching the API or invoking the caller's continuation.
    const auto same_session = [api, alive = api->lifetime_token(),
                               client = api->client_lifetime_weak(),
                               generation = api->get_client().connection_generation(),
                               connection = api->get_connection_state(),
                               epoch = get_printer_state().network_state().klippy_epoch()] {
        return !alive.expired() && !client.expired() && api->get_connection_state() == connection &&
               api->get_client().connection_generation() == generation &&
               get_printer_state().network_state().klippy_epoch() == epoch;
    };
    // A macro can decline G28 on the console and still return success. A stale
    // subscription value cannot confirm this particular attempt, especially with Always.
    IMoonrakerAPI::JsonCallback verified = guard.bg_cb(
        "ensure_homed_then::verified", [same_session, then, failed](const json& response) {
            if (!same_session()) {
                failed(MoonrakerError::connection_lost());
            } else if (!query_confirms_homing(response)) {
                failed(MoonrakerError::validation_error(
                    "printer.objects.query",
                    "G28 did not confirm XYZ homing. Check the printer console."));
            } else {
                get_printer_state().app_motion_activity().note_still_active();
                if (then) {
                    then();
                }
            }
        });
    IMoonrakerAPI::ErrorCallback error = guard.bg_cb("ensure_homed_then::error", failed);

    // A homing macro can still be moving when G28 acks, so idle_timeout reads
    // "Printing" into the continuation. That episode is ours: without this the
    // motion guard refuses the continuation's move as an external operation.
    get_printer_state().app_motion_activity().note_episode_send();
    api->execute_gcode(
        "G28",
        guard.bg_cb("ensure_homed_then::g28_done",
                    [api, same_session, verified, error, failed]() {
                        if (!same_session()) {
                            failed(MoonrakerError::connection_lost());
                            return;
                        }
                        api->get_client().send_jsonrpc(
                            "printer.objects.query",
                            {{"objects", {{"toolhead", json::array({"homed_axes"})}}}}, verified,
                            error);
                    }),
        error, IMoonrakerAPI::kHomingTimeoutMs, /*silent=*/false,
        /*on_queued=*/nullptr,
        /*caller_surfaces_errors=*/caller_surfaces);
}

} // namespace helix
