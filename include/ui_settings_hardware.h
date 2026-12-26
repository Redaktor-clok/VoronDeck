// Copyright (C) 2025-2026 356C LLC
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "ui_observer_guard.h"

#include "klipper_config_editor.h"
#include "lvgl/lvgl.h"
#include "overlay_base.h"
#include "static_panel_registry.h"

#include <string>
#include <vector>

namespace helix::settings {

/**
 * @class HardwareSettingsOverlay
 * @brief Overlay for hardware and device settings
 *
 * Provides action rows for hardware health, camera, fans, sensors,
 * LEDs, power devices and spoolman. Each row opens an existing overlay
 * for the respective feature.
 *
 * @pattern Overlay (lazy init)
 * @threading Main thread only
 */
class HardwareSettingsOverlay : public OverlayBase {
  public:
    void register_callbacks() override;

    const char* get_name() const override {
        return "Devices";
    }
    const char* xml_component() const override {
        return "settings_hardware_overlay";
    }

    /// Default create() plus the live Hardware Health row binding.
    lv_obj_t* create(lv_obj_t* parent) override;
    void on_activate() override;

  protected:
    void on_deactivating(DeactivateReason reason) override;

  private:
    void refresh_nozzles();
    void select_nozzle(int index);
    void save_diameter(int index);

    void read_diameter(double expected = 0);
    void write_diameter(const std::string& section, double from, double to);
    void finish_edit(bool success);

    system::KlipperConfigEditor nozzle_editor_;
    bool saving_ = false;
    double current_mm_ = 0;
    ObserverGuard tool_observer_;
    ObserverGuard extruder_observer_;
    std::string printer_id_;
    std::vector<std::string> nozzle_keys_;
    std::string selected_key_;
};

inline HardwareSettingsOverlay& get_hardware_settings_overlay() {
    return lazy_global<HardwareSettingsOverlay>("HardwareSettingsOverlay");
}

/**
 * @brief Bind the Hardware Health row to live validation state
 *
 * Points the row's label at the issue-count summary and its icon colour at
 * hardware_status_level. The row lives inside settings_hardware_overlay, so
 * only something holding that tree can reach the widgets by name.
 *
 * @param overlay_root A settings_hardware_overlay tree
 */
void bind_hardware_health_row(lv_obj_t* overlay_root);

} // namespace helix::settings
