// Copyright (C) 2025-2026 356C LLC
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

/**
 * @file height_layer_dwell.h
 * @brief When a layer number derived from commanded Z may be shown.
 *
 * A macro may purge while parked but occupies one line in the file. A
 * travel move advances the file without feeding filament. Require both
 * counters to advance before accepting Z, even for the first layer.
 */

#include <algorithm>
#include <utility>

namespace helix {

inline constexpr double kHeightLayerDwellSeconds = 1.5;

struct HeightLayerSample {
    double clock_s = 0.0;
    double file_progress = 0.0;
    double filament_mm = 0.0;
    int layer = 0;
};

struct HeightLayerTracker {
    HeightLayerSample last;
    int candidate = 0;
    double since_s = 0.0;

    /// Zero means no Z-derived layer yet. A lift raises Z, so use the lower
    /// endpoint of a printing interval. Keep the lowest candidate throughout
    /// the dwell so a continuously rising spiral vase also advances.
    [[nodiscard]] int track(HeightLayerSample now, int shown) {
        if (now.clock_s == last.clock_s) {
            return shown; // another delta for the same print_stats sample
        }
        const auto before = std::exchange(last, now);
        if (!before.layer || now.clock_s < before.clock_s) {
            candidate = 0;
            return shown;
        }
        if (now.file_progress <= before.file_progress || now.filament_mm <= before.filament_mm) {
            return shown;
        }
        const int layer = std::min(before.layer, now.layer);
        if (layer == shown) {
            candidate = 0;
            return shown;
        }
        if (!candidate) {
            candidate = layer;
            since_s = now.clock_s;
            return shown;
        }
        candidate = std::min(candidate, layer);
        if (now.clock_s - since_s < kHeightLayerDwellSeconds) {
            return shown;
        }
        return std::exchange(candidate, 0);
    }
};

} // namespace helix
