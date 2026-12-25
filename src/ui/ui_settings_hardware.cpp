// Copyright (C) 2025-2026 356C LLC
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ui_settings_hardware.h"

#include "ui_callback_helpers.h"
#include "ui_nav.h"
#include "ui_panel_power.h"
#include "ui_settings_fans.h"
#include "ui_settings_led.h"
#include "ui_settings_sensors.h"
#include "ui_spoolman_overlay.h"
#include "ui_toast_manager.h"

#include "app_globals.h"
#include "display_numbering.h"
#include "hardware_validator.h"
#include "i_moonraker_api.h"
#include "nozzle_preferences.h"
#include "observer_factory.h"
#include "printer_state.h"
#include "theme_manager.h"
#include "tool_state.h"
#include "ui/ui_widget_helpers.h"

#if HELIX_HAS_CAMERA
// Defined in src/ui/panel_widgets/camera_widget.cpp; that directory is not on
// the include path, so forward-declare rather than including the header.
namespace helix {
bool open_standalone_camera_fullscreen(lv_obj_t* parent_screen);
}
#endif

#include <spdlog/fmt/fmt.h>
#include <spdlog/spdlog.h>

namespace helix::settings {

void HardwareSettingsOverlay::register_callbacks() {
    register_xml_callbacks({
        {"on_nozzle_tool_changed",
         [](lv_event_t* e) {
             get_hardware_settings_overlay().select_nozzle(ui::event_selected(e));
         }},
        {"on_nozzle_diameter_changed",
         [](lv_event_t* e) {
             get_hardware_settings_overlay().save_diameter(ui::event_selected(e));
         }},
        {"on_camera_view_clicked",
         [](lv_event_t*) {
#if HELIX_HAS_CAMERA
             helix::open_standalone_camera_fullscreen(
                 get_hardware_settings_overlay().parent_screen_);
#else
             spdlog::debug("[HardwareSettingsOverlay] Camera support disabled in this build");
#endif
         }},
        {"on_fans_settings_clicked",
         [](lv_event_t*) {
             get_fan_settings_overlay().show(get_hardware_settings_overlay().parent_screen_);
         }},
        {"on_filament_sensors_clicked",
         [](lv_event_t*) {
             get_sensor_settings_overlay().show(get_hardware_settings_overlay().parent_screen_);
         }},
        {"on_led_settings_clicked",
         [](lv_event_t*) {
             get_led_settings_overlay().show(get_hardware_settings_overlay().parent_screen_);
         }},
        {"on_power_devices_clicked",
         [](lv_event_t*) {
             helix::ui::open_power_panel(get_hardware_settings_overlay().parent_screen_);
         }},
        {"on_spoolman_settings_clicked",
         [](lv_event_t*) {
             auto& overlay = helix::ui::get_spoolman_overlay();
             if (IMoonrakerAPI* api = get_moonraker_api()) {
                 overlay.set_api(api);
             }
             overlay.show(get_hardware_settings_overlay().parent_screen_);
         }},
    });
}

lv_obj_t* HardwareSettingsOverlay::create(lv_obj_t* parent) {
    if (!OverlayBase::create(parent)) {
        return nullptr;
    }
    bind_hardware_health_row(overlay_root_);
    return overlay_root_;
}

void HardwareSettingsOverlay::on_activate() {
    OverlayBase::on_activate();
    selected_key_.clear();
    auto& tools = ToolState::instance();
    auto& temperatures = get_printer_state().temperature_state();
    const auto refresh = [token = lifetime_.token()](HardwareSettingsOverlay* self, int) {
        if (!token.expired() && self->is_visible()) {
            self->refresh_nozzles();
        }
    };
    tool_observer_ = ui::observe<int>(tools.get_tools_version_subject(), this, refresh,
                                      tools.get_subjects_lifetime());
    extruder_observer_ = ui::observe<int>(temperatures.get_extruder_version_subject(), this,
                                          refresh, temperatures.get_subjects_lifetime());
    refresh_nozzles();
}

void HardwareSettingsOverlay::on_deactivating(DeactivateReason) {
    tool_observer_.reset();
    extruder_observer_.reset();
}

void HardwareSettingsOverlay::refresh_nozzles() {
    auto* group = ui::find_required(overlay_root_, "group_nozzles", get_name());
    auto* row = ui::find_required(group, "row_nozzle_tool", get_name());
    auto* dropdown = ui::find_required(row, "dropdown", get_name());
    if (!dropdown) {
        return;
    }

    const auto& tools = ToolState::instance();
    const auto printer = Config::get_instance()->get_active_printer_id();
    if (printer != printer_id_) {
        selected_key_.clear();
        printer_id_ = printer;
    }
    // One choice per physical nozzle. Multiple filament lanes often feed the same nozzle.
    nozzle_keys_.clear();
    std::string labels;
    int active = 0;
    int selected = -1;
    for (const auto& head : tools.physical_heads()) {
        if (!head.extruder_name || !is_extruder_name(*head.extruder_name)) {
            continue;
        }
        const auto label = ui::tool_label(head.tool_indices.front());
        std::string key = *head.extruder_name;
        if (tools.heads_share_heater()) {
            key += "_" + label;
        }
        if (head.holds_tool(tools.active_tool_index())) {
            active = static_cast<int>(nozzle_keys_.size());
        }
        if (key == selected_key_) {
            selected = static_cast<int>(nozzle_keys_.size());
        }
        nozzle_keys_.push_back(key);
        if (!labels.empty()) {
            labels += '\n';
        }
        labels += label;
    }
    lv_obj_set_flag(group, LV_OBJ_FLAG_HIDDEN, printer.empty() || nozzle_keys_.empty());
    if (printer.empty() || nozzle_keys_.empty()) {
        selected_key_.clear();
        return;
    }
    lv_obj_set_flag(row, LV_OBJ_FLAG_HIDDEN, nozzle_keys_.size() == 1);
    if (labels != lv_dropdown_get_options(dropdown)) {
        lv_dropdown_set_options(dropdown, labels.c_str());
    }
    const int index = selected < 0 ? active : selected;
    lv_dropdown_set_selected(dropdown, index);
    select_nozzle(index);
}

void HardwareSettingsOverlay::select_nozzle(int index) {
    const auto& config = *Config::get_instance();
    if (index < 0 || static_cast<size_t>(index) >= nozzle_keys_.size() || printer_id_.empty() ||
        printer_id_ != config.get_active_printer_id()) {
        return;
    }
    auto* row = ui::find_required(overlay_root_, "row_nozzle_diameter", get_name());
    auto* dropdown = ui::find_required(row, "dropdown", get_name());
    if (!dropdown) {
        return;
    }
    selected_key_ = nozzle_keys_[index];
    const auto extruder = selected_key_.substr(0, selected_key_.find('_'));
    const auto& discovery = get_printer_state().get_discovery();
    std::string options = lv_tr("Auto");
    if (const auto& machine = discovery.fit_machine()) {
        const double mm =
            nozzle::configured_mm(extruder, discovery.heaters(), machine->nozzle_diameters);
        if (mm > 0) {
            options += fmt::format(" · {:g} {}", mm, lv_tr("mm"));
        }
    }
    for (int size : nozzle::sizes_um) {
        if (size > 0) {
            options += fmt::format("\n{:g} {}", size / 1000.0, lv_tr("mm"));
        }
    }
    if (options != lv_dropdown_get_options(dropdown)) {
        lv_dropdown_set_options(dropdown, options.c_str());
    }
    lv_dropdown_set_selected(dropdown, nozzle::selection(config, selected_key_));
}

void HardwareSettingsOverlay::save_diameter(int index) {
    auto& config = *Config::get_instance();
    if (printer_id_ != config.get_active_printer_id()) {
        refresh_nozzles();
        return;
    }
    if (!nozzle::save(config, selected_key_, index)) {
        ToastManager::instance().show(ToastSeverity::ERROR, lv_tr("Failed to save settings"));
        refresh_nozzles();
    }
}

void bind_hardware_health_row(lv_obj_t* overlay_root) {
    lv_obj_t* row =
        helix::ui::find_required(overlay_root, "row_hardware_health", "HardwareSettingsOverlay");
    if (!row) {
        return;
    }

    lv_obj_t* label = helix::ui::find_required(row, "label", "HardwareSettingsOverlay");
    if (label) {
        lv_label_bind_text(
            label,
            get_printer_state().hardware_validation_state().get_hardware_issues_label_subject(),
            "%s");
    }

    // Tint the icon so criticality is legible without opening the overlay.
    // Neither style matches at OK, leaving the icon on the variant="secondary"
    // colour the XML gives it.
    lv_obj_t* row_icon = helix::ui::find_required(row, "row_icon", "HardwareSettingsOverlay");
    if (row_icon) {
        lv_subject_t* level =
            get_printer_state().hardware_validation_state().get_hardware_status_level_subject();
        auto& theme = ThemeManager::instance();
        lv_obj_bind_style(row_icon, theme.get_style(StyleRole::IconWarning), LV_PART_MAIN, level,
                          static_cast<int>(HardwareStatusLevel::ATTENTION));
        lv_obj_bind_style(row_icon, theme.get_style(StyleRole::IconDanger), LV_PART_MAIN, level,
                          static_cast<int>(HardwareStatusLevel::CRITICAL));
    }

    spdlog::debug("[HardwareSettingsOverlay] Hardware health row bound to live status");
}

} // namespace helix::settings
