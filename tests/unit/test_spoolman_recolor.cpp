// SPDX-License-Identifier: GPL-3.0-or-later

#include "moonraker_api_mock.h"
#include "moonraker_client_mock.h"
#include "printer_state.h"
#include "spoolman_slot_saver.h"

#include "../catch_amalgamated.hpp"

using namespace helix;

TEST_CASE("A spool color edit leaves other spools of its filament untouched", "[spoolman]") {
    PrinterState state;
    MoonrakerClientMock client;
    MoonrakerAPIMock api(client, state);
    auto& mock = client.spoolman_mock();
    SpoolInfo a;
    a.id = 42;
    a.vendor_id = 17;
    a.material = "PLA";
    a.filament_id = 111;
    a.color_hex = "#FF0000";
    a.initial_weight_g = 750;
    a.spool_weight_g = 120;
    auto b = a;
    b.id = 43;
    mock.get_mock_spools() = {a, b};
    mock.next_created_filament_id = 500;
    auto edit = a;
    edit.color_hex = "#0000FF";
    edit.comment = "Blue";
    const bool stale = GENERATE(false, true);
    if (stale) {
        mock.get_mock_spools().front().filament_id = 112;
    }
    bool saved = false;
    bool failed = false;
    SpoolmanSlotSaver::save_spool_edits(
        api, a, edit, [&]() { saved = true; }, [&](const MoonrakerError&) { failed = true; });
    CHECK(saved == !stale);
    CHECK(failed == stale);
    CHECK(mock.filament_updates.empty());
    if (stale) {
        CHECK(mock.created_filaments.empty());
        CHECK(mock.spool_updates.empty());
        return;
    }
    REQUIRE(mock.created_filaments.size() == 1);
    const auto& copy = mock.created_filaments.front();
    CHECK(copy.at("vendor_id") == 17);
    CHECK(copy.at("weight") == 750);
    CHECK(copy.at("spool_weight") == 120);
    CHECK(copy.at("color_hex") == "0000FF");
    CHECK_FALSE(copy.contains("id"));
    REQUIRE(mock.spool_updates.size() == 1);
    CHECK(mock.spool_updates.front().spool_id == 42);
    CHECK(mock.spool_updates.front().patch.at("filament_id") == 500);
    CHECK(mock.spool_updates.front().patch.at("comment") == "Blue");
}
