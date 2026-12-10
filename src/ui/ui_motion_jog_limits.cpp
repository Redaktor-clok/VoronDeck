// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui_panel_motion.h"

#include "printer_motion_state.h"

#include <algorithm>

std::optional<helix::AxisKeypadParams>
helix::keypad_params_for_axis(const AxisBounds& bounds, Axis axis, double commanded_mm) {
    float min = 0.0f, max = 0.0f;
    switch (axis) {
    case Axis::X:
        if (!bounds.has_x)
            return std::nullopt;
        min = bounds.x_min;
        max = bounds.x_max;
        break;
    case Axis::Y:
        if (!bounds.has_y)
            return std::nullopt;
        min = bounds.y_min;
        max = bounds.y_max;
        break;
    case Axis::Z:
        if (!bounds.has_z)
            return std::nullopt;
        // The Z floor holds for a typed Z as for a jog; the Z-offset screen goes below it.
        min = std::max(bounds.z_min, static_cast<float>(kZJogFloorMm));
        max = bounds.z_max;
        if (min > max)
            return std::nullopt;
        commanded_mm = std::clamp(commanded_mm, static_cast<double>(min), static_cast<double>(max));
        break;
    }
    return AxisKeypadParams{min, max, static_cast<float>(commanded_mm), min < 0.0f};
}

bool helix::z_direction_blocked(bool z_homed, bool bounds_known, double z, double z_min,
                                double z_max, double direction_mm) {
    if (!z_homed || !bounds_known || direction_mm == 0.0) {
        return false;
    }
    // The reading is truncated to kPositionResolutionMm, so a head parked at
    // the bound can read up to that much short of it. What a press could still
    // move from there is below what the clamp's margin already gives away.
    const double tolerance = kPositionResolutionMm + AxisMove::kEpsilonMm;
    if (direction_mm > 0.0) {
        return z >= z_max - tolerance;
    }
    return z <= z_min + tolerance;
}
