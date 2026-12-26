// SPDX-License-Identifier: GPL-3.0-or-later

#include "ui_button.h"
#include "ui_component_keypad.h"
#include "ui_error_reporting.h"
#include "ui_modal.h"
#include "ui_panel_filament.h"

#include "ams_state.h"
#include "connection_state.h"
#include "filament_sensor_manager.h"
#include "i_moonraker_api.h"
#include "i_moonraker_client.h"
#include "klippy_state.h"
#include "manual_filament.h"
#include "printer_state.h"
#include "tool_state.h"
#include "translation_loader.h"

#include <algorithm>
#include <functional>
#include <memory>
#include <utility>

using namespace helix;

namespace {
using helix::ManualFeed;

std::string preference_prefix(bool unload) {
    return Config::get_instance()->df() +
           (unload ? "filament/manual_unload/" : "filament/manual_load/");
}

// A keypad is a navigation overlay. Close the dialog first and reopen it
// with the edited draft; accepting a number must never start the motor.
class FeedDialog final : public Modal {
  public:
    using Action = std::function<void(ManualFeed, bool)>;
    FeedDialog(ManualFeed value, bool macro, Action action)
        : value_(value), macro_(macro), action_(std::move(action)) {}

    const char* get_name() const override {
        return "Manual filament";
    }
    const char* component_name() const override {
        return "manual_filament_modal";
    }

    static void open(ManualFeed value, bool macro, Action action) {
        const char* attrs[] = {
            "heading",    value.unload ? lv_tr("Manual unloading") : lv_tr("Manual loading"),
            "action",     value.unload ? lv_tr("Unload") : lv_tr("Load"),
            "hide_macro", macro ? "false" : "true",
            nullptr};
        if (!Modal::show_owned(std::make_unique<FeedDialog>(value, macro, std::move(action)),
                               lv_screen_active(), attrs)) {
            NOTIFY_WARNING(lv_tr("Not available now"));
        }
    }

    void on_show() override {
        wire_ok_button();
        wire_cancel_button();
        if (macro_) {
            wire_tertiary_button();
        }
        wire_quaternary_button("feed_distance");
        wire_quinary_button("feed_speed");
        ui_button_set_text(find_widget("feed_distance"),
                           fmt::format("{} {}", value_.distance_mm, lv_tr("mm")).c_str());
        ui_button_set_text(find_widget("feed_speed"),
                           fmt::format("{} {}", value_.speed_tenths / 10.0, lv_tr("mm/s")).c_str());
    }

    void on_ok() override {
        finish(false);
    }
    void on_tertiary() override {
        if (macro_)
            finish(true);
    }
    void on_quaternary() override {
        edit(false);
    }
    void on_quinary() override {
        edit(true);
    }

  private:
    ManualFeed value_;
    bool macro_;
    Action action_;

    void finish(bool macro) {
        auto action = std::move(action_);
        auto value = value_;
        hide(ModalCloseReason::ButtonPress);
        if (action)
            action(value, macro);
    }

    void edit(bool speed) {
        const auto value = value_;
        auto reopen = [value, speed, macro = macro_, action = action_](float input) {
            auto next = value;
            if (speed) {
                next.speed_tenths = static_cast<int>(std::lround(input * 10));
            } else {
                next.distance_mm = static_cast<int>(std::lround(input));
            }
            open(next.valid() ? next : value, macro, action);
        };
        ui_keypad_config_t keypad{};
        keypad.initial_value =
            speed ? value.speed_tenths / 10.0f : static_cast<float>(value.distance_mm);
        keypad.min_value = speed ? 0.5f : 1.0f;
        keypad.max_value =
            speed ? ManualFeed::max_speed / 10.0f : static_cast<float>(ManualFeed::max_distance);
        keypad.title_label = speed ? lv_tr("Speed") : lv_tr("Length:");
        keypad.unit_label = speed ? lv_tr("mm/s") : lv_tr("mm");
        keypad.allow_decimal = speed;
        keypad.max_fraction_digits = speed ? 1 : 0;
        keypad.on_confirm = reopen;
        keypad.on_cancel = [reopen, initial = keypad.initial_value]() { reopen(initial); };
        hide(ModalCloseReason::ButtonPress);
        if (!ui_keypad_show(&keypad))
            keypad.on_cancel();
    }
};

bool can_feed(PrinterState& state, IMoonrakerAPI* api) {
    auto& network = state.network_state();
    return api && api->is_connected() &&
           lv_subject_get_int(network.get_printer_connection_state_subject()) ==
               static_cast<int>(ConnectionState::CONNECTED) &&
           lv_subject_get_int(network.get_klippy_state_subject()) ==
               static_cast<int>(KlippyState::READY) &&
           !print_blocks_filament_op(state.print_state().get_print_lifecycle(), false) &&
           !state.is_external_blocking_operation_active();
}

} // namespace

bool FilamentPanel::manual_feed_available() const {
    const auto& hw = printer_state_.get_discovery();
    if (AmsState::instance().get_backend() || hw.mmu_type() != AmsType::NONE || hw.has_mmu() ||
        hw.has_tool_changer() || ToolState::instance().has_multiple_toolheads() ||
        FilamentSensorManager::instance().is_sensor_available(FilamentSensorRole::TOOLHEAD)) {
        return false;
    }
    const auto& macros = hw.get_macros();
    return std::none_of(macros.begin(), macros.end(), [](const auto& name) {
        return name.find("CUT_FILAMENT") != std::string::npos ||
               name.find("FILAMENT_CUT") != std::string::npos ||
               name.find("CUTTER") != std::string::npos;
    });
}

void FilamentPanel::choose_filament_feed(bool unload) {
    auto normal = [this, unload] {
        if (unload)
            handle_unload_button();
        else
            handle_load_button();
    };
    if (!manual_feed_available()) {
        normal();
        return;
    }
    if (operation_guard_.is_active()) {
        NOTIFY_WARNING(lv_tr("Operation already in progress"));
        return;
    }
    if (cancel_pending_preheat())
        return;
    const auto plan = unload ? current_unload_plan() : current_load_plan();
    const bool macro = plan.tier == ui::FilamentTier::Macro;
    if (!macro && plan.tier != ui::FilamentTier::RawGcode) {
        normal();
        return;
    }
    auto* cfg = Config::get_instance();
    const auto prefix = preference_prefix(unload);
    ManualFeed feed{unload, cfg->get<int>(prefix + "distance_mm", 25),
                    cfg->get<int>(prefix + "speed_tenths", 50)};
    if (!feed.valid())
        feed = ManualFeed{unload};
    FeedDialog::open(
        feed, macro,
        [this, normal, token = object_lifetime_.token(), printer = cfg->get_active_printer_id(),
         api = api_](ManualFeed selected, bool use_macro) {
            if (token.expired())
                return;
            if (api_ != api || printer != Config::get_instance()->get_active_printer_id() ||
                !manual_feed_available() || !can_feed(printer_state_, api_) ||
                operation_guard_.is_active()) {
                NOTIFY_WARNING(lv_tr("Wait until the printer is idle and ready."));
                return;
            }
            if (use_macro) {
                const auto live = selected.unload ? current_unload_plan() : current_load_plan();
                if (live.tier == ui::FilamentTier::Macro)
                    normal();
                else
                    NOTIFY_WARNING(lv_tr("Not available now"));
                return;
            }
            start_manual_feed(selected.unload, selected.distance_mm, selected.speed_tenths);
        });
}

void FilamentPanel::start_manual_feed(bool unload, int distance_mm, int speed_tenths) {
    const ManualFeed feed{unload, distance_mm, speed_tenths};
    if (!feed.valid()) {
        NOTIFY_WARNING(lv_tr("Invalid value"));
        return;
    }
    const auto printer = Config::get_instance()->get_active_printer_id();
    auto same_printer = [this, printer, api = api_]() {
        return api_ == api && printer == Config::get_instance()->get_active_printer_id();
    };
    auto current = [this, same_printer]() {
        return same_printer() && manual_feed_available() && can_feed(printer_state_, api_) &&
               printer_state_.temperature_state().active_extruder_name() == "extruder";
    };
    if (!current()) {
        NOTIFY_WARNING(lv_tr("Not available now"));
        return;
    }

    // Only the explicit manual choice takes this path. No priming move,
    // tip shaping, lane operation, macro or sensor-driven extra travel.
    ui::PreheatRequest request;
    request.op = unload ? ui::FilamentHeatOp::Unload : ui::FilamentHeatOp::Load;
    request.owner = this;
    request.log_tag = "[ManualFeed]";
    request.fallback_material = preset_preheat_material();
    request.run = [this, current, same_printer, feed](ui::FilamentOpTicket ticket) {
        if (!current() || operation_guard_.is_active()) {
            if (auto* heater = ui::get_filament_op_heater())
                heater->op_failed(ticket);
            NOTIFY_WARNING(lv_tr("Wait until the printer is idle and ready."));
            return;
        }
        op_heat_ticket_ = ticket;
        const auto op = feed.unload ? FilamentOp::Unload : FilamentOp::Load;
        op_started(op);
        begin_operation_guard(feed.timeout_ms() + 10000);
        const auto generation = operation_generation_;
        auto pending = [this, generation]() {
            return generation == operation_generation_ && operation_guard_.is_active();
        };
        auto fail = [this, pending, op]() {
            if (!pending())
                return;
            operation_guard_.end();
            heat_op_failed();
            op_failed(op);
        };
        auto send = [this, current, same_printer, pending, feed, op,
                     fail](const nlohmann::json& reply) {
            if (!pending())
                return;
            if (!current()) {
                fail();
                NOTIFY_WARNING(lv_tr("Wait until the printer is idle and ready."));
                return;
            }
            using Pointer = nlohmann::json::json_pointer;
            const auto number = [&reply](const char* path) {
                const Pointer key(path);
                return reply.contains(key) && reply[key].is_number() ? reply[key].get<double>()
                                                                     : 0.0;
            };
            const Pointer tool("/result/status/toolhead/extruder");
            const Pointer hot("/result/status/extruder/can_extrude");
            const Pointer state("/result/status/print_stats/state");
            if (!reply.contains(state) ||
                (reply[state] != "standby" && reply[state] != "paused" &&
                 reply[state] != "complete" && reply[state] != "cancelled")) {
                fail();
                NOTIFY_WARNING(lv_tr("Wait until the printer is idle and ready."));
                return;
            }
            const double distance =
                number("/result/status/configfile/settings/extruder/max_extrude_only_distance");
            const double speed =
                number("/result/status/configfile/settings/extruder/max_extrude_only_velocity");
            const auto script =
                feed.script(distance, speed, number("/result/status/gcode_move/speed_factor"),
                            number("/result/status/gcode_move/extrude_factor"));
            if (!reply.contains(tool) || reply[tool] != "extruder" || !reply.contains(hot) ||
                !reply[hot].is_boolean()) {
                fail();
                NOTIFY_WARNING(lv_tr("Failed to read config. Check connection."));
                return;
            }
            if (reply[hot] != true || !is_extrusion_allowed()) {
                fail();
                NOTIFY_WARNING(lv_tr("Extruder too cold"));
                return;
            }
            if (script.empty()) {
                fail();
                if (distance > 0 && distance < feed.distance_mm) {
                    NOTIFY_WARNING(lv_tr("Maximum length: {} mm"), distance);
                } else if (speed > 0 && speed < feed.speed_tenths / 10.0) {
                    NOTIFY_WARNING(lv_tr("Maximum speed: {} mm/s"), speed);
                } else {
                    NOTIFY_WARNING(lv_tr("Failed to read config. Check connection."));
                }
                return;
            }
            api_->execute_gcode(
                script,
                object_lifetime_.bg_cb(
                    "manual_feed_done",
                    [this, pending, op, feed, same_printer]() {
                        if (!pending())
                            return;
                        operation_guard_.end();
                        heat_op_succeeded();
                        op_succeeded(op);
                        // Our own move can still hold idle_timeout in Printing after M400.
                        // Persist success only for the printer that accepted the move.
                        if (!same_printer())
                            return;
                        auto* cfg = Config::get_instance();
                        const auto prefix = preference_prefix(feed.unload);
                        if (cfg->get<int>(prefix + "distance_mm", 25) != feed.distance_mm ||
                            cfg->get<int>(prefix + "speed_tenths", 50) != feed.speed_tenths) {
                            cfg->set(prefix + "distance_mm", feed.distance_mm);
                            cfg->set(prefix + "speed_tenths", feed.speed_tenths);
                            if (!cfg->save())
                                NOTIFY_WARNING(lv_tr("Could not save filament"));
                        }
                    }),
                object_lifetime_.bg_cb(
                    "manual_feed_failed",
                    [pending, fail, feed](const MoonrakerError& error) {
                        if (!pending())
                            return;
                        fail();
                        if (error.type == MoonrakerErrorType::TIMEOUT) {
                            NOTIFY_WARNING(
                                lv_tr("Extrude may still be running — response timed out"));
                        } else if (feed.unload) {
                            ui::notify_error_tr(TR_NOOP("Failed to unload: {}"), error);
                        } else {
                            ui::notify_error_tr(TR_NOOP("Failed to load filament: {}"), error);
                        }
                    }),
                feed.timeout_ms(), false, nullptr, true);
        };
        api_->get_client().send_jsonrpc(
            "printer.objects.query",
            {{"objects",
              {{"configfile", {"settings"}},
               {"toolhead", {"extruder"}},
               {"print_stats", {"state"}},
               {"extruder", {"can_extrude"}},
               {"gcode_move", {"speed_factor", "extrude_factor"}}}}},
            object_lifetime_.bg_cb("manual_feed_limits", std::move(send)),
            object_lifetime_.bg_cb("manual_feed_query_failed",
                                   [pending, fail](const MoonrakerError&) {
                                       if (!pending())
                                           return;
                                       fail();
                                       NOTIFY_WARNING(
                                           lv_tr("Failed to read config. Check connection."));
                                   }),
            8000);
    };
    if (auto* heater = ui::get_filament_op_heater()) {
        heater->run_after_preheat(std::move(request));
    } else {
        request.run(0);
    }
}
