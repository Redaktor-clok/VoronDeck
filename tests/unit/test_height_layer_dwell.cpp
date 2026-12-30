// Copyright (C) 2025-2026 356C LLC
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file test_height_layer_dwell.cpp
 * @brief When a layer derived from commanded Z may be shown.
 *
 * Run with: ./build/bin/helix-tests "[layer_tracking][zhop]"
 *
 * The numbers model a 0.4mm Z-hop over 0.13mm layers: the hop reads three
 * layers above the one printing, for well under a second.
 */

#include "height_layer_dwell.h"

#include "../catch_amalgamated.hpp"

using helix::HeightLayerTracker;
using helix::kHeightLayerDwellSeconds;

TEST_CASE("Height layer dwell: Z needs sustained evidence, including on join",
          "[layer_tracking][zhop]") {
    HeightLayerTracker tracker;
    CHECK(tracker.track({100.0, 0.1, 2.0, 38}, 0) == 0);
    CHECK(tracker.track({101.0, 0.2, 2.1, 38}, 0) == 0);
    CHECK(tracker.track({101.0 + kHeightLayerDwellSeconds - 0.1, 0.3, 2.2, 38}, 0) == 0);
    CHECK(tracker.track({101.0 + kHeightLayerDwellSeconds, 0.4, 2.3, 38}, 0) == 38);
}

TEST_CASE("Height layer dwell: hops and duplicate ticks cannot confirm a layer",
          "[layer_tracking][zhop]") {
    HeightLayerTracker tracker;
    CHECK(tracker.track({100.0, 0.1, 1.0, 38}, 38) == 38);
    CHECK(tracker.track({100.5, 0.2, 1.2, 41}, 38) == 38);
    CHECK(tracker.track({101.0, 0.3, 1.3, 41}, 38) == 38);
    CHECK(tracker.track({101.0, 0.4, 1.4, 41}, 38) == 38);
    CHECK(tracker.track({101.5, 0.5, 1.5, 38}, 38) == 38);
    CHECK(tracker.track({102.0, 0.6, 1.6, 39}, 38) == 38);
    CHECK(tracker.track({102.5, 0.7, 1.7, 39}, 38) == 38);
    CHECK(tracker.track({104.0, 0.8, 1.8, 39}, 38) == 39);
}
