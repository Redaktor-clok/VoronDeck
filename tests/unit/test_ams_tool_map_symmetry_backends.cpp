// Copyright (C) 2025-2026 356C LLC
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file test_ams_tool_map_symmetry_backends.cpp
 * @brief Every backend must state its tool map the same both ways.
 *
 * QIDI Box, CFS, ToolChanger and Mock each publish the mapping twice:
 *
 *   - SlotInfo::mapped_tool           (slot -> tool) — the AMS panel's lane badge
 *   - AmsSystemInfo::tool_to_slot_map (tool -> slot) — helix::ui::resolve_op_button_slot,
 *     which picks the lane the filament panel's Load/Unload/Purge buttons act on
 *
 * QIDI shipped the reverse direction alone. CFS shipped the mirror image: it
 * parsed `box.map` into tool_to_slot_map and then stamped `mapped_tool =
 * global_index` unconditionally on every slot, so after a BOX_MODIFY_TN remap
 * the op buttons were right and the badge was wrong. ToolChanger's
 * set_tool_mapping() and reset_tool_mappings() wrote the forward map only. The
 * mock wrote mapped_tool straight onto its registry entries in three places and
 * left the registry's forward map empty, so any test built on those modes was
 * asserting against a state no real backend can produce.
 *
 * ToolChanger carries an extra rule these tests also pin: a tool NUMBER and a
 * slot INDEX are deliberately not interchangeable there. change_tool() takes a
 * slot and emits `SELECT_TOOL TOOL="tool <name>"`, naming the physical tool, to
 * bypass ASSIGN_TOOL remapping — a tap on lane 2 mounts lane 2's toolhead — while
 * `toolchanger.tool_number` reports the ASSIGNED number of whatever is on the
 * carriage. Anything crossing between the two must go through the map.
 *
 * ACE is the control case: it has no per-slot tool mapping at all (one extruder
 * fed by any lane, set_tool_mapping NOT_SUPPORTED), so the right answer there is
 * "no map", and the resolver's current_slot fallback is what makes that correct.
 */

#include "ui_update_queue.h"

#include "../lvgl_test_fixture.h"
#include "../test_helpers/backend_user_edit.h"
#include "ams_backend_mock.h"
#include "ams_backend_toolchanger.h"
#include "ams_remap.h"
#include "ams_tool_map_sync.h"
#include "ams_types.h"
#include "config.h"
#include "filament_op_slot_resolver.h"
#include "moonraker_error.h"
#include "toolchanger_addon.h"

#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "../catch_amalgamated.hpp"
#include "hv/json.hpp"

using json = nlohmann::json;
using helix::ui::resolve_op_button_slot;

namespace {

// Slot -> tool as the AMS panel reads it, by global index.
int mapped_tool_of(const helix::AmsSystemInfo& info, int global_index) {
    const auto* slot = info.get_slot_global(global_index);
    return slot ? slot->mapped_tool : -99; // -99: slot absent, distinct from "unmapped"
}

// Tool -> slot as resolve_op_button_slot reads it.
int slot_of_tool(const helix::AmsSystemInfo& info, int tool) {
    if (tool < 0 || tool >= static_cast<int>(info.tool_to_slot_map.size())) {
        return -99; // no entry at all — the shape that caused the bug
    }
    return info.tool_to_slot_map[static_cast<size_t>(tool)];
}

/// Assert the two directions are inverses of each other across the whole system.
///
/// The generic half of every case below: whatever the mapping is, a lane that
/// claims tool T must be the lane tool T resolves to, and vice versa. A
/// one-sided write fails here even if the case's own expectations are updated.
void require_symmetric(const helix::AmsSystemInfo& info) {
    for (int i = 0; i < info.total_slots; ++i) {
        int tool = mapped_tool_of(info, i);
        if (tool >= 0) {
            INFO("slot " << i << " claims T" << tool);
            CHECK(slot_of_tool(info, tool) == i);
        }
    }
    for (int t = 0; t < static_cast<int>(info.tool_to_slot_map.size()); ++t) {
        int slot = info.tool_to_slot_map[static_cast<size_t>(t)];
        if (slot >= 0) {
            INFO("T" << t << " resolves to slot " << slot);
            CHECK(mapped_tool_of(info, slot) == t);
        }
    }
}

// --- CFS ------------------------------------------------------------------

/// Minimal single-unit stock box payload with a caller-supplied `map`.
///
/// Occupancy fields are held constant (all four bays present) so the mapping is
/// the only thing under test; see make_single_unit_box in test_ams_backend_cfs.cpp
/// for the vender/remain_len presence rules being satisfied here.
json cfs_box_with_map(const json& map_obj) {
    json box = json::parse(R"({
        "state": "connect",
        "filament": 0,
        "auto_refill": 1,
        "enable": 1,
        "filament_useup": 0,
        "T1": {
            "state": "connect",
            "filament": "None",
            "temperature": "27",
            "dry_and_humidity": "48",
            "version": "1.1.3",
            "sn": "SERIAL",
            "material_type": ["101001", "101001", "101001", "101001"],
            "color_value": ["0FF0000", "000FF00", "00000FF", "0FFFFFF"],
            "change_color_num": ["-1", "-1", "-1", "-1"],
            "vender": ["unknown", "unknown", "unknown", "unknown"],
            "remain_len": ["52", "52", "52", "52"]
        }
    })");
    if (!map_obj.is_null()) {
        box["map"] = map_obj;
    }
    return box;
}

/// Drives the real CFS backend's protected status handler and captures gcode.
///
/// Deliberately NOT named CfsTestAccess / CfsRemapHelper — those live at file
/// scope in test_ams_backend_cfs.cpp, and a second definition of either name in
/// this translation unit would be an ODR violation.

// --- ToolChanger ----------------------------------------------------------

/// Drives the real toolchanger backend's protected status handler.
class ToolChangerMapProbe : public helix::AmsBackendToolChanger {
  public:
    explicit ToolChangerMapProbe(int tool_count) : helix::AmsBackendToolChanger(nullptr, nullptr) {
        std::vector<std::string> names;
        names.reserve(static_cast<size_t>(tool_count));
        for (int i = 0; i < tool_count; ++i) {
            names.push_back("T" + std::to_string(i));
        }
        set_discovered_tools(std::move(names));
        // check_preconditions() refuses everything while the backend is stopped.
        running_ = true;
    }
    ~ToolChangerMapProbe() override {
        // change_tool()'s dispatch is resolved by a gcode ack that never comes
        // here; draining keeps scripts/check_update_queue_leaks.py quiet.
        helix::ui::UpdateQueue::instance().drain();
    }

    void feed(const json& status) {
        handle_status_update(
            json{{"method", "notify_status_update"}, {"params", json::array({status, 0.0})}});
    }

    // client_ is null, so ensure_homed_then() routes straight to execute_gcode();
    // both overloads are captured because dispatch paths use the 2-arg form.
    helix::AmsError execute_gcode(const std::string& gcode) override {
        captured.push_back(gcode);
        return helix::AmsErrorHelper::success();
    }
    helix::AmsError execute_gcode(const std::string& gcode,
                                  helix::SharedCallback<void()> on_complete) override {
        captured.push_back(gcode);
        if (on_complete) {
            on_complete();
        }
        return helix::AmsErrorHelper::success();
    }
    // A dispatch that unwinds on a rejection sends through this form.
    helix::AmsError execute_gcode(const std::string& gcode,
                                  helix::SharedCallback<void()> on_complete,
                                  helix::SharedCallback<void(const MoonrakerError&)> on_error,
                                  bool /*silent*/) override {
        if (defer_remaps && gcode.rfind("ASSIGN_TOOL ", 0) == 0) {
            captured.push_back(gcode);
            remap_errors.push_back(std::move(on_error));
            return helix::AmsErrorHelper::success();
        }
        return execute_gcode(gcode, std::move(on_complete));
    }

    void seed_map(std::vector<int> map) {
        system_info_.tool_to_slot_map = std::move(map);
        helix::printer::sync_tool_map_from_forward(system_info_, /*identity_fallback=*/false);
    }

    bool mapping_ready() const {
        return remap_ready();
    }
    void fail_remap(size_t index, MoonrakerErrorType type) {
        MoonrakerError error;
        error.type = type;
        remap_errors.at(index)(error);
    }
    bool defer_remaps = false;
    std::vector<helix::SharedCallback<void(const MoonrakerError&)>> remap_errors;
    std::vector<std::string> captured;
};

} // namespace

// =====================================================================
// CFS — box.map is the one source; mapped_tool is derived from it
// =====================================================================

// =====================================================================
// ToolChanger — ASSIGN_TOOL remap, and tool number != slot index
// =====================================================================

TEST_CASE_METHOD(LVGLTestFixture, "ToolChanger remap and reset keep both map directions",
                 "[ams][toolchanger][tool_map]") {
    ToolChangerMapProbe backend(4);
    auto identity = [&] {
        const auto info = backend.get_system_info();
        REQUIRE(info.total_slots == 4);
        REQUIRE(info.tool_to_slot_map.size() == 4);
        for (int i = 0; i < 4; ++i) {
            CHECK(mapped_tool_of(info, i) == i);
            CHECK(slot_of_tool(info, i) == i);
            CHECK(resolve_op_button_slot(info, i, 4) == i);
        }
        require_symmetric(info);
    };
    identity();
    int tool = 0, slot = 2;
    SECTION("direct mapping") {
        REQUIRE(backend.set_tool_mapping(tool, slot).success());
    }
    SECTION("slot edit uses the same swap without dropping filament fields") {
        tool = 3;
        slot = 1;
        auto edit = backend.get_slot_info(slot);
        edit.mapped_tool = tool;
        edit.material = "PETG";
        REQUIRE(helix::test::apply_edit(backend, slot, edit).success());
        CHECK(backend.get_slot_info(slot).material == "PETG");
    }
    const auto info = backend.get_system_info();
    CHECK(slot_of_tool(info, tool) == slot);
    CHECK(mapped_tool_of(info, slot) == tool);
    CHECK(slot_of_tool(info, slot) == tool);
    CHECK(mapped_tool_of(info, tool) == slot);
    CHECK(resolve_op_button_slot(info, tool, 4) == slot);
    require_symmetric(info);
    REQUIRE(backend.captured.size() == 1);
    CHECK(backend.captured[0] == "ASSIGN_TOOL TOOL=\"tool T" + std::to_string(tool) +
                                     "\" N=1000\n" + "ASSIGN_TOOL TOOL=\"tool T" +
                                     std::to_string(slot) + "\" N=" + std::to_string(tool) + "\n" +
                                     "ASSIGN_TOOL TOOL=\"tool T" + std::to_string(tool) +
                                     "\" N=" + std::to_string(slot));
    REQUIRE(backend.reset_tool_mappings().success());
    REQUIRE(backend.captured.size() == 2);
    identity();
}

TEST_CASE("ToolChanger apply_user_edit ignores the default mapped_tool (-1)",
          "[ams][backend][slot-edit-remap]") {
    // A Spoolman sync builds a default SlotInfo: no mapping is stated, so the
    // live map stays and nothing is sent.
    ToolChangerMapProbe backend(4);
    REQUIRE(backend.get_slot_info(1).mapped_tool == 1);

    helix::SlotInfo info; // mapped_tool defaults to -1
    info.material = "PLA";
    REQUIRE(helix::test::apply_edit(backend, 1, info).success());

    for (const auto& g : backend.captured) {
        CHECK(g.rfind("ASSIGN_TOOL ", 0) != 0);
    }
    CHECK(backend.get_slot_info(1).mapped_tool == 1);
    require_symmetric(backend.get_system_info());
}

TEST_CASE("ToolChanger without klipper-toolchanger has no remap route",
          "[ams][toolchanger][tool_map][medusahc]") {
    // A changer driven by its own T<n> macros (MedusaHC without
    // klipper-toolchanger) has no ASSIGN_TOOL and no tool-number indirection:
    // its T<n> macros name the physical tool outright. Klipper answers an
    // unknown command by logging it and carrying on, so the refusal has to
    // happen here - sending it reads as a successful remap, and the print runs
    // on the firmware's own mapping with nothing to show for the user's pick.
    ToolChangerMapProbe backend(6);
    helix::toolchanger_addon::ToolCommands own_commands;
    own_commands.present = true;
    own_commands.provider_name = "MedusaHC";
    own_commands.select_prefix = "T";
    backend.set_tool_commands(own_commands);

    // The file's own tool numbers are the only thing left to change, so the
    // route is a rewrite of the job. It carries the user's pick, so can_remap()
    // is true - but it writes no table, so the AMS edit overlay's inline tool
    // dropdown stays hidden and print-start takes no generic send.
    CHECK(backend.get_remap_strategy() == helix::AmsBackend::RemapStrategy::GcodeRewrite);
    CHECK(helix::printer::can_remap(backend));
    CHECK_FALSE(helix::printer::can_write_mapping_table(backend));

    backend.captured.clear();
    CHECK_FALSE(backend.set_tool_mapping(/*tool_number=*/2, /*slot_index=*/4).success());
    CHECK(backend.captured.empty());

    // The restore path is the same command and must refuse for the same reason.
    backend.captured.clear();
    backend.reset_tool_mappings();
    CHECK(backend.captured.empty());
}

TEST_CASE("ToolChanger with klipper-toolchanger keeps its remap route",
          "[ams][toolchanger][tool_map]") {
    // resolve_tool_commands() returns an ABSENT capability when [toolchanger]
    // is present, because SELECT_TOOL and ASSIGN_TOOL are then the machine's
    // own answer. The default-constructed probe is that machine.
    ToolChangerMapProbe backend(6);

    CHECK(backend.get_remap_strategy() == helix::AmsBackend::RemapStrategy::Native);
    CHECK(helix::printer::can_write_mapping_table(backend));

    backend.captured.clear();
    REQUIRE(backend.set_tool_mapping(/*tool_number=*/2, /*slot_index=*/4).success());
    CHECK(backend.captured.back() == "ASSIGN_TOOL TOOL=\"tool T2\" N=1000\n"
                                     "ASSIGN_TOOL TOOL=\"tool T4\" N=2\n"
                                     "ASSIGN_TOOL TOOL=\"tool T2\" N=4");
}

TEST_CASE("ToolChanger change_tool takes a SLOT and bypasses the remap",
          "[ams][toolchanger][tool_map]") {
    // The distinction this backend depends on. After T0 is assigned to physical
    // tool 2, tapping lane 2 must still mount lane 2 — SELECT_TOOL resolves
    // through the toolchanger's own list, deliberately ignoring ASSIGN_TOOL. If
    // a future change ever "helpfully" routes change_tool through the map, this
    // emits T=0 and the wrong toolhead comes off the dock.
    ToolChangerMapProbe backend(4);
    backend.feed(json{{"toolchanger", {{"status", "ready"}, {"tool_number", -1}}}});
    REQUIRE(backend.set_tool_mapping(0, 2).success());
    backend.captured.clear();

    REQUIRE(backend.change_tool(2).success());
    REQUIRE_FALSE(backend.captured.empty());
    CHECK(backend.captured.back() == "SELECT_TOOL TOOL=\"tool T2\"");
}

TEST_CASE("ToolChanger resolves the carriage lane through the map",
          "[ams][toolchanger][tool_map]") {
    // toolchanger.tool_number is the ASSIGNED number, not the slot index.
    // Treating it as an index stamped LOADED on the lane that merely shares an
    // index with the number, and offered Unload there.
    ToolChangerMapProbe backend(4);
    REQUIRE(backend.set_tool_mapping(0, 2).success());
    backend.feed(json{{"toolchanger", {{"status", "ready"}, {"tool_number", 0}}}});

    auto info = backend.get_system_info();
    CHECK(info.current_tool == 0); // the G-code number klipper reported
    CHECK(info.current_slot == 2); // the physical toolhead it names
    CHECK(backend.get_current_slot() == 2);

    const auto* seated = info.get_slot_global(2);
    REQUIRE(seated != nullptr);
    CHECK(seated->status == helix::SlotStatus::LOADED);
    const auto* lane0 = info.get_slot_global(0);
    REQUIRE(lane0 != nullptr);
    CHECK(lane0->status == helix::SlotStatus::AVAILABLE);

    CHECK(backend.can_unload_from_toolhead(2));
    CHECK_FALSE(backend.can_unload_from_toolhead(0));
}

TEST_CASE("ToolChanger identity mapping still reads tool_number as the lane",
          "[ams][toolchanger][tool_map]") {
    // Guard on the fallback: with no remap in effect the pre-existing behaviour
    // (and test_ams_toolchanger_per_slot_loaded.cpp) must be unchanged.
    ToolChangerMapProbe backend(4);
    backend.feed(json{{"toolchanger", {{"status", "ready"}, {"tool_number", 2}}}});

    CHECK(backend.get_current_slot() == 2);
    CHECK(backend.is_filament_loaded());
    CHECK(backend.slot_is_actively_loaded(2));
    CHECK_FALSE(backend.slot_is_actively_loaded(0));
}

// =====================================================================
// Mock — the test double must not model an impossible state
// =====================================================================

TEST_CASE("Mock apply_user_edit does not change slot status", "[ams][mock]") {
    // Same contract as every real backend: status is firmware-derived, so this
    // path carries filament metadata only. It used to drop `status` in silence,
    // which cost a debugging cycle — a test helper wrote status through here,
    // nothing took effect, and the resulting failures read as implementation
    // bugs. force_slot_status() is the path that works.
    helix::AmsBackendMock backend(4);
    backend.set_operation_delay(0);
    backend.force_slot_status(1, helix::SlotStatus::EMPTY);
    REQUIRE(backend.get_slot_info(1).status == helix::SlotStatus::EMPTY);

    helix::SlotInfo edit = backend.get_slot_info(1);
    edit.status = helix::SlotStatus::LOADED; // ignored
    edit.material = "PETG";                  // applied
    REQUIRE(helix::test::apply_edit(backend, 1, edit).success());

    auto after = backend.get_slot_info(1);
    CHECK(after.status == helix::SlotStatus::EMPTY);
    CHECK(after.material == "PETG");

    // And the documented path does take effect.
    backend.force_slot_status(1, helix::SlotStatus::AVAILABLE);
    CHECK(backend.get_slot_info(1).status == helix::SlotStatus::AVAILABLE);
}

// =====================================================================
// QIDI Box — value_t<N> remap must publish both directions
// =====================================================================

// =====================================================================
// ACE — no per-slot tool mapping exists, and that is the correct answer
// =====================================================================

namespace {

// Distinct from AmsBackendAceTestHelper in test_ams_backend_ace.cpp — same
// idiom (subclass to reach the protected REST parse hooks), different name so
// the two translation units don't collide.

} // namespace

namespace {
// Model ASSIGN_TOOL's deletion by the physical tool's old number. Every target
// must be vacant before writing, otherwise Klipper's next deletion loses a head.
std::map<int, int> replay_assignments(const std::vector<std::string>& scripts,
                                      std::vector<int> tool_numbers) {
    std::map<int, int> routing;
    for (size_t slot = 0; slot < tool_numbers.size(); ++slot) {
        if (tool_numbers[slot] >= 0) {
            routing[tool_numbers[slot]] = static_cast<int>(slot);
        }
    }
    for (const auto& script : scripts) {
        std::istringstream lines(script);
        for (std::string line; std::getline(lines, line);) {
            INFO(line);
            REQUIRE(line.rfind("ASSIGN_TOOL TOOL=\"tool T", 0) == 0);
            const int slot = std::stoi(line.substr(line.find("tool T") + 6));
            const int number = std::stoi(line.substr(line.find(" N=") + 3));
            REQUIRE(slot >= 0);
            REQUIRE(slot < static_cast<int>(tool_numbers.size()));
            REQUIRE((routing.count(number) == 0 || routing[number] == slot));
            if (tool_numbers[slot] >= 0) {
                routing.erase(tool_numbers[slot]);
            }
            routing[number] = slot;
            tool_numbers[slot] = number;
        }
    }
    return routing;
}
} // namespace

TEST_CASE_METHOD(LVGLTestFixture,
                 "ToolChanger swap and cycle reset are collision-free single scripts",
                 "[ams][toolchanger][tool_map][toolchanger-swap]") {
    ToolChangerMapProbe backend(4);
    REQUIRE(backend.set_tool_mapping(0, 1).success());
    REQUIRE(backend.captured.size() == 1);
    REQUIRE(backend.set_tool_mapping(1, 2).success());
    REQUIRE(backend.captured.size() == 2);
    CHECK(backend.get_tool_mapping() == std::vector<int>{1, 2, 0, 3});
    require_symmetric(backend.get_system_info());
    auto routed = replay_assignments(backend.captured, {0, 1, 2, 3});
    CHECK(routed == std::map<int, int>{{0, 1}, {1, 2}, {2, 0}, {3, 3}});

    REQUIRE(backend.reset_tool_mappings().success());
    REQUIRE(backend.captured.size() == 3); // Entire reset is ONE request.
    routed = replay_assignments(backend.captured, {0, 1, 2, 3});
    CHECK(routed == std::map<int, int>{{0, 0}, {1, 1}, {2, 2}, {3, 3}});
    require_symmetric(backend.get_system_info());
    REQUIRE(backend.reset_tool_mappings().success());
    REQUIRE(backend.set_tool_mapping(0, 0).success());
    CHECK(backend.captured.size() == 3); // No-op emits nothing.
}

TEST_CASE_METHOD(LVGLTestFixture,
                 "ToolChanger parked holders and listed spares are never overwritten",
                 "[ams][toolchanger][tool_map][toolchanger-swap]") {
    ToolChangerMapProbe backend(4);
    backend.seed_map({-1, 1, 2, -1});
    REQUIRE(backend.set_tool_mapping(1, 0).success());
    REQUIRE(backend.set_tool_mapping(2, 3).success());
    REQUIRE(backend.captured.size() == 2);
    auto routed = replay_assignments(backend.captured, {-1, 1, 2, -1});
    CHECK(routed == std::map<int, int>{{1, 0}, {2, 3}, {1000, 1}, {1001, 2}});
    CHECK(backend.get_tool_mapping() == std::vector<int>{-1, 0, 3, -1});
    require_symmetric(backend.get_system_info());
    // Even before a status echo, reset must avoid both parked numbers.
    REQUIRE(backend.reset_tool_mappings().success());
    routed = replay_assignments(backend.captured, {-1, 1, 2, -1});
    CHECK(routed == std::map<int, int>{{0, 0}, {1, 1}, {2, 2}, {3, 3}});

    ToolChangerMapProbe listed(2);
    listed.feed({{"toolchanger", {{"tool_numbers", {0, 1, 1000}}}}});
    REQUIRE(listed.set_tool_mapping(0, 1).success());
    REQUIRE(listed.captured.size() == 1);
    CHECK(listed.captured[0].find("N=1001\n") != std::string::npos);
}

TEST_CASE_METHOD(LVGLTestFixture,
                 "ToolChanger rejected or interrupted swaps reconcile before retry",
                 "[ams][toolchanger][tool_map][toolchanger-swap]") {
    ToolChangerMapProbe backend(3);
    backend.defer_remaps = true;
    REQUIRE(backend.set_tool_mapping(0, 1).success());
    REQUIRE(backend.get_tool_mapping() == std::vector<int>{1, 0, 2});
    SECTION("queue refusal restores both directions and retry actually sends") {
        backend.fail_remap(0, MoonrakerErrorType::QUEUE_FULL);
        REQUIRE(backend.mapping_ready());
        CHECK(backend.get_tool_mapping() == std::vector<int>{0, 1, 2});
        require_symmetric(backend.get_system_info());
        REQUIRE(backend.set_tool_mapping(0, 1).success());
        REQUIRE(backend.captured.size() == 2);
        CHECK(backend.captured[0] == backend.captured[1]);
    }
    SECTION("older failure cannot roll back a newer optimistic assignment") {
        REQUIRE(backend.set_tool_mapping(1, 2).success());
        backend.fail_remap(0, MoonrakerErrorType::NOT_READY);
        CHECK_FALSE(backend.mapping_ready());
        CHECK(backend.get_tool_mapping() == std::vector<int>{1, 2, 0});
        backend.feed(
            {{"toolchanger", {{"tool_names", {"T0", "T1", "T2"}}, {"tool_numbers", {0, 1, 2}}}}});
        backend.fail_remap(1, MoonrakerErrorType::CONNECTION_LOST);
        CHECK(backend.mapping_ready());
        CHECK(backend.get_tool_mapping() == std::vector<int>{0, 1, 2});
    }
    SECTION("partial script or timeout waits for an authoritative readback") {
        backend.fail_remap(0, MoonrakerErrorType::TIMEOUT);
        REQUIRE_FALSE(backend.mapping_ready());
        CHECK_FALSE(backend.set_tool_mapping(0, 1).success());
        CHECK_FALSE(backend.reset_tool_mappings().success());
        CHECK(backend.captured.size() == 1);
        // Bad or incomplete data cannot certify the optimistic table.
        backend.feed({{"toolchanger", {{"tool_names", {"T0", "T1"}}, {"tool_numbers", {0}}}}});
        CHECK_FALSE(backend.mapping_ready());
        // The script parked T0 and installed T1, then failed: no restart needed.
        backend.feed({{"toolchanger",
                       {{"tool_names", {"tool T0", "tool T1", "tool T2"}},
                        {"tool_numbers", {1000, 0, 2}},
                        {"tool_number", 1000}}}});
        REQUIRE(backend.mapping_ready());
        CHECK(backend.get_tool_mapping() == std::vector<int>{1, -1, 2});
        CHECK(backend.get_current_slot() == 0);
        require_symmetric(backend.get_system_info());
        REQUIRE(backend.reset_tool_mappings().success());
        auto final = replay_assignments({backend.captured.back()}, {1000, 0, 2});
        CHECK(final == std::map<int, int>{{0, 0}, {1, 1}, {2, 2}});
    }
    SECTION("reconnect listing supersedes stale callback and resolves mounted head") {
        backend.feed({{"toolchanger",
                       {{"tool_names", {"T2", "T0", "T1"}},
                        {"tool_numbers", {1, 2, 0}},
                        {"tool_number", 2}}}});
        backend.fail_remap(0, MoonrakerErrorType::CONNECTION_LOST);
        REQUIRE(backend.mapping_ready());
        CHECK(backend.get_tool_mapping() == std::vector<int>{1, 2, 0});
        CHECK(backend.get_current_slot() == 0);
        // Delta with unchanged names still updates the authoritative map.
        backend.feed({{"toolchanger", {{"tool_numbers", {2, 0, 1}}}}});
        CHECK(backend.get_tool_mapping() == std::vector<int>{0, 1, 2});
        CHECK(backend.get_current_slot() == 2);
    }
}
