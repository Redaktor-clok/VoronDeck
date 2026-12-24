// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file test_afc_lane_data_tool_keys.cpp
 * @brief Applying lane_data under AFC's laneN → T(n) key change (AFC-Klipper-Add-On #832).
 *
 * The DB read runs once. Only unclaimed keys can wait for a later mapping.
 */

#include "ams_backend_afc.h"
#include "ams_types.h"
#include "test_helpers/afc_lane_feed.h"

#include <string>

#include "../catch_amalgamated.hpp"

using namespace helix;
using helix::test::feed_lane_data;
using helix::test::feed_lane_status;

namespace {

/// A dev-shaped record: keyed by T(n), lane identity only implicit in the key.
nlohmann::json tool_record(const char* color, const char* material, const char* name,
                           const char* vendor, int spool_id) {
    return {{"color", color},
            {"material", material},
            {"name", name},
            {"vendor_name", vendor},
            {"spool_id", spool_id}};
}

constexpr uint32_t kDefaultColor = kAmsDefaultSlotColor;

} // namespace

TEST_CASE("T-keyed lane_data applies through the tool mapping", "[afc][lane_data][tool_keys]") {
    AmsBackendAfc afc(nullptr, nullptr);
    helix::test::init_afc_lanes(afc, {"lane1", "lane2"});

    // Non-identity numbering on purpose: T5 → lane2 proves the join goes
    // through the mapping, not through index arithmetic.
    feed_lane_status(afc, "lane1", {{"map", "T0"}});
    feed_lane_status(afc, "lane2", {{"map", "T5"}});

    feed_lane_data(afc, {
                            {"T0", tool_record("#FF0000", "PLA", "Red PLA", "Overture", 7)},
                            {"T5", tool_record("#00FF00", "PETG", "Green PETG", "Prusament", 9)},
                        });

    CHECK(afc.get_slot_info(0).color_rgb == 0xFF0000);
    CHECK(afc.get_slot_info(0).spool_name == "Red PLA");
    CHECK(afc.get_slot_info(0).brand == "Overture");
    CHECK(afc.get_slot_info(0).spoolman_id == 7);
    CHECK(afc.get_slot_info(1).color_rgb == 0x00FF00);
    CHECK(afc.get_slot_info(1).material == "PETG");
}

TEST_CASE("multi-mapped lane receives its records from every T key",
          "[afc][lane_data][tool_keys]") {
    AmsBackendAfc afc(nullptr, nullptr);
    helix::test::init_afc_lanes(afc, {"lane1", "lane2"});

    const auto blue = tool_record("#0000FF", "ASA", "Blue ASA", "Polymaker", 3);
    const nlohmann::json data{{"T16", blue},
                              {"T17", blue},
                              {"T1", tool_record("#FFFF00", "TPU", "Yellow TPU", "Sunlu", 4)}};
    const bool db_first = GENERATE(false, true);
    if (db_first) {
        feed_lane_data(afc, data);
    }
    feed_lane_status(afc, "lane1", {{"map", {"T16", "T17"}}, {"current_map", "T16"}});
    feed_lane_status(afc, "lane2", {{"map", "T1"}});
    if (!db_first) {
        feed_lane_data(afc, data);
    }
    CHECK(afc.get_slot_info(0).color_rgb == 0x0000FF);
    CHECK(afc.get_slot_info(0).brand == "Polymaker");
    CHECK(afc.get_slot_info(1).color_rgb == 0xFFFF00);

    // Reassign both a primary tool and an alias without changing either spool.
    feed_lane_status(afc, "lane1", {{"map", {"T16", "T1"}}, {"current_map", "T1"}});
    feed_lane_status(afc, "lane2", {{"map", "T17"}});
    CHECK(afc.get_slot_info(0).mapped_tool == 1);
    CHECK(afc.get_slot_info(0).spoolman_id == 3);
    CHECK(afc.get_slot_info(1).mapped_tool == 17);
    CHECK(afc.get_slot_info(1).spoolman_id == 4);
}

TEST_CASE("lane-name keys still apply without any tool mapping", "[afc][lane_data][tool_keys]") {
    AmsBackendAfc afc(nullptr, nullptr);
    helix::test::init_afc_lanes(afc, {"lane1", "lane2"});

    // Old firmware: keys are lane names and arrive before any mapping exists.
    feed_lane_data(afc, {{"lane1", {{"color", "#FF0000"}, {"material", "PLA"}}}});

    CHECK(afc.get_slot_info(0).color_rgb == 0xFF0000);
    CHECK(afc.get_slot_info(0).material == "PLA");
}

TEST_CASE("a T-only payload never bootstraps the slot registry", "[afc][lane_data][tool_keys]") {
    AmsBackendAfc afc(nullptr, nullptr);

    feed_lane_data(afc, {
                            {"T0", tool_record("#FF0000", "PLA", "Red PLA", "Overture", 7)},
                            {"T1", tool_record("#00FF00", "PETG", "Green PETG", "Prusament", 9)},
                        });

    // T0 and T1 name tools, never undiscovered lanes.
    CHECK(afc.get_system_info().total_slots == 0);
}

TEST_CASE("T-keyed payload arriving before the mapping is parked and replayed",
          "[afc][lane_data][tool_keys]") {
    AmsBackendAfc afc(nullptr, nullptr);
    helix::test::init_afc_lanes(afc, {"lane1", "lane2"});

    feed_lane_data(afc, {{"T0", tool_record("#FF0000", "PLA", "Red PLA", "Overture", 7)}});
    CHECK(afc.get_slot_info(0).color_rgb == kDefaultColor); // parked, not dropped

    feed_lane_status(afc, "lane2", {{"prep", true}});
    CHECK(afc.get_slot_info(0).color_rgb == kDefaultColor);
    // A mapping for a DIFFERENT tool leaves T0 parked.
    feed_lane_status(afc, "lane2", {{"map", "T1"}});
    CHECK(afc.get_slot_info(0).color_rgb == kDefaultColor);
    CHECK(afc.get_slot_info(1).color_rgb == kDefaultColor);

    feed_lane_status(afc, "lane1", {{"map", "T0"}});
    CHECK(afc.get_slot_info(0).color_rgb == 0xFF0000);
    CHECK(afc.get_slot_info(0).spool_name == "Red PLA");
    CHECK(afc.get_slot_info(0).brand == "Overture");
}
