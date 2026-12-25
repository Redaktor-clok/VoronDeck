// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string_view>

namespace helix::chamber::iheater {
// iHeater owns the elements. Its air probe and its setpoint are two separate
// Klipper status objects. Only M141 may write the setpoint.
inline constexpr char sensor[] = "temperature_sensor iHeater_S";
inline constexpr char controller[] = "gcode_macro CHAMBER_VARS";
inline constexpr char target[] = "chamber_target";
inline constexpr char primary[] = "heater_generic iHeater_H";
inline constexpr char secondary[] = "heater_generic iHeater_H_1";
inline constexpr double max_celsius = 80.0;

inline bool is_element(std::string_view name) {
    return name == primary || name == secondary;
}
} // namespace helix::chamber::iheater
