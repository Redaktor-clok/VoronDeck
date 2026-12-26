// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <spdlog/fmt/fmt.h>

#include <cmath>
#include <cstdint>
#include <string>

namespace helix {

// Speed is stored in tenths of mm/s, so editing, saving and re-opening a
// decimal keypad value cannot accumulate rounding errors.
struct ManualFeed {
    bool unload = false;
    int distance_mm = 25;
    int speed_tenths = 50;

    static constexpr int max_distance = 1000;
    static constexpr int max_speed = 500;

    bool valid() const {
        return distance_mm >= 1 && distance_mm <= max_distance && speed_tenths >= 5 &&
               speed_tenths <= max_speed;
    }

    uint32_t timeout_ms() const {
        return valid() ? 30000u + (10000u * distance_mm) / speed_tenths : 0;
    }

    // M220/M221 affect E-only moves too. Account for the live multipliers
    // without changing them, even if Klipper rejects the script mid-move.
    std::string script(double distance_limit, double speed_limit, double speed_factor,
                       double flow_factor) const {
        if (!valid() || !std::isfinite(distance_limit) || distance_limit < distance_mm ||
            !std::isfinite(speed_limit) || speed_limit < speed_tenths / 10.0 ||
            !std::isfinite(speed_factor) || speed_factor < 0.1 || speed_factor > 5.0 ||
            !std::isfinite(flow_factor) || flow_factor < 0.1 || flow_factor > 5.0) {
            return {};
        }
        const double e = (unload ? -distance_mm : distance_mm) / flow_factor;
        const double f = speed_tenths * 6.0 / speed_factor;
        return fmt::format("SAVE_GCODE_STATE NAME=VORONDECK_MANUAL_FEED\n"
                           "M83\nG1 E{} F{}\n"
                           "RESTORE_GCODE_STATE NAME=VORONDECK_MANUAL_FEED MOVE=0\nM400",
                           e, f);
    }
};

} // namespace helix
