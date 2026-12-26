// SPDX-License-Identifier: GPL-3.0-or-later

#include "manual_filament.h"

#include <limits>

#include "../catch_amalgamated.hpp"

TEST_CASE("Manual feed makes one signed move at the selected rate", "[filament][manual_feed]") {
    const helix::ManualFeed load{false, 37, 45};
    const helix::ManualFeed unload{true, 80, 30};
    CHECK(load.script(50, 25, 1, 1) ==
          "SAVE_GCODE_STATE NAME=VORONDECK_MANUAL_FEED\nM83\nG1 E37 F270\n"
          "RESTORE_GCODE_STATE NAME=VORONDECK_MANUAL_FEED MOVE=0\nM400");
    CHECK(unload.script(80, 3, 1, 1) ==
          "SAVE_GCODE_STATE NAME=VORONDECK_MANUAL_FEED\nM83\nG1 E-80 F180\n"
          "RESTORE_GCODE_STATE NAME=VORONDECK_MANUAL_FEED MOVE=0\nM400");
    CHECK(unload.script(80, 3, 1.5, 0.8).find("\nG1 E-100 F120\n") != std::string::npos);
    const helix::ManualFeed slow{true, 150, 5};
    CHECK(slow.timeout_ms() > 300000);
}

TEST_CASE("Manual feed refuses invalid settings and Klipper limits", "[filament][manual_feed]") {
    const helix::ManualFeed feed{true, 55, 75};
    CHECK(feed.script(50, 25, 1, 1).empty());
    CHECK(feed.script(80, 7, 1, 1).empty());
    CHECK(feed.script(80, 25, 0, 1).empty());
    CHECK(feed.script(80, 25, 1, 0).empty());
    CHECK(feed.script(80, 25, std::numeric_limits<double>::quiet_NaN(), 1).empty());
    for (auto invalid : {helix::ManualFeed{true, 0, 50}, helix::ManualFeed{false, -5, 50},
                         helix::ManualFeed{true, 25, 0}, helix::ManualFeed{false, 25, 501},
                         helix::ManualFeed{true, 1001, 5}}) {
        CHECK(invalid.script(2000, 100, 1, 1).empty());
    }
}
