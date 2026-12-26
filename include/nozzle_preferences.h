// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "klipper_config_editor.h"
#include "klipper_extruder_naming.h"
#include "text_io.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace helix::settings::nozzle {

// The first row shows the live value, never a local override.
inline constexpr std::array sizes_um{0,   100, 150, 200,  250,  300,  350,  400,
                                     500, 600, 800, 1000, 1200, 1500, 1800, 2000};

inline double requested_mm(int index) {
    return index > 0 && static_cast<size_t>(index) < sizes_um.size() ? sizes_um[index] / 1000.0
                                                                     : 0.0;
}

inline bool same_diameter_mm(double a, double b) {
    return a > 0 && b > 0 && std::abs(a - b) < 0.000001;
}

// Refuse to edit a stale file, an unresolved include, or an ambiguous value.
inline bool matches(const system::ConfigSection& section, const std::string& extruder, double mm) {
    if (!is_extruder_name(extruder) || section.name != extruder) {
        return false;
    }
    bool found = false;
    for (const auto& key : section.keys) {
        if (key.name != "nozzle_diameter") {
            continue;
        }
        const auto value = text_io::parse_double(
            text_io::trim(std::string_view(key.value).substr(0, key.value.find_first_of("#;"))));
        if (found || key.is_multiline || !value || !same_diameter_mm(*value, mm)) {
            return false;
        }
        found = true;
    }
    return found;
}

} // namespace helix::settings::nozzle
