// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "config.h"
#include "klipper_extruder_naming.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <set>
#include <string>
#include <vector>

namespace helix::settings::nozzle {

// Store a physical measurement in micrometres, never the menu position. Zero means Auto.
inline constexpr std::array sizes_um{0,   100, 150, 200,  250,  300,  350,  400,
                                     500, 600, 800, 1000, 1200, 1500, 1800, 2000};

// FitMachine lists diameters in ascending extruder-number order, even with gaps.
// If an extruder did not report a diameter, do not borrow its neighbour's value.
inline double configured_mm(const std::string& extruder, const std::vector<std::string>& heaters,
                            const std::vector<double>& diameters) {
    std::set<int> ids;
    for (const auto& name : heaters) {
        if (auto n = tool_number_for_extruder(name)) {
            ids.insert(*n);
        }
    }
    const auto number = tool_number_for_extruder(extruder);
    if (!number || ids.size() != diameters.size() || !ids.count(*number)) {
        return 0;
    }
    const double mm = diameters[std::distance(ids.begin(), ids.find(*number))];
    return std::isfinite(mm) && mm > 0.0 ? mm : 0.0;
}

inline int selection(const Config& config, const std::string& key) {
    if (key.empty() || config.get_active_printer_id().empty()) {
        return 0;
    }
    const int size = config.get<int>(config.df() + "nozzle_sizes_um/" + key, 0);
    const auto it = std::find(sizes_um.begin(), sizes_um.end(), size);
    return it == sizes_um.end() ? 0 : static_cast<int>(it - sizes_um.begin());
}

inline bool save(Config& config, const std::string& key, int index) {
    if (key.empty() || config.is_read_only() || config.get_active_printer_id().empty() ||
        index < 0 || static_cast<size_t>(index) >= sizes_um.size()) {
        return false;
    }
    const auto path = config.df() + "nozzle_sizes_um/" + key;
    const int previous = config.get<int>(path, 0);
    config.set(path, sizes_um[index]);
    if (selection(config, key) == index && config.save()) {
        return true;
    }
    config.set(path, previous);
    return false;
}

} // namespace helix::settings::nozzle
