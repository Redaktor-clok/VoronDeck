// Copyright (C) 2025-2026 356C LLC
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file test_afc_device_actions_config.cpp
 * @brief Unit tests for AFC config-backed device actions (Phase 3)
 *
 * Tests for AFC configuration file integration with device actions:
 * - Hub & Cutter settings (from AFC.cfg)
 * - Tip Forming settings (from AFC_Macro_Vars.cfg)
 * - Purge & Wipe settings (from AFC.cfg [AFC] poop/wipe + [AFC_poop] purge_length)
 * - Purge/wipe toggles via G-code (AFC_TOGGLE_MACRO)
 * - Tip forming section visibility based on TipMethod
 */

#include "afc_config_manager.h"
#include "ams_backend_afc.h"
#include "ams_types.h"
#include "moonraker_api_mock.h"
#include "moonraker_client_mock.h"
#include "printer_state.h"
#include "test_helpers/afc_test_access.h"

#include <algorithm>
#include <any>
#include <string>
#include <type_traits>
#include <vector>

#include "../catch_amalgamated.hpp"

using namespace helix;
using namespace helix::printer;

// Sample AFC.cfg content for tests — includes [AFC] poop/wipe and [AFC_poop] purge_length
static const char* kSampleAfcCfg = R"(
[AFC]
tool_start: direct
poop: True
wipe: False

[AFC_poop]
purge_length: 100

[AFC_hub Turtle_1]
cut: True
cut_dist: 42.5
afc_bowden_length: 450
assisted_retract: False
)";

// Sample AFC_Macro_Vars.cfg content for tests
static const char* kSampleMacroVarsCfg = R"(
[gcode_macro AFC_MacroVars]
variable_ramming_volume: 20
variable_unloading_speed_start: 80
variable_cooling_tube_length: 15
variable_cooling_tube_retraction: 35
)";

namespace helix {

/**
 * @brief Test helper to access AmsBackendAfc private config members
 */
class AmsBackendAfcConfigHelper {
  public:
    static void set_configs_loaded(AmsBackendAfc& backend, bool loaded) {
        AfcTestAccess::configs_loaded(backend) = loaded;
    }

    static AfcConfigManager* get_afc_config(AmsBackendAfc& backend) {
        return AfcTestAccess::afc_config(backend).get();
    }

    static AfcConfigManager* get_macro_vars_config(AmsBackendAfc& backend) {
        return AfcTestAccess::macro_vars_config(backend).get();
    }

    static void create_configs(AmsBackendAfc& backend, IMoonrakerAPI* api = nullptr) {
        AfcTestAccess::afc_config(backend) = std::make_unique<AfcConfigManager>(api);
        AfcTestAccess::macro_vars_config(backend) = std::make_unique<AfcConfigManager>(api);
    }

    static void load_test_configs(AmsBackendAfc& backend, IMoonrakerAPI* api = nullptr) {
        create_configs(backend, api);
        AfcTestAccess::afc_config(backend)->load_from_string(kSampleAfcCfg, "AFC/AFC.cfg");
        AfcTestAccess::macro_vars_config(backend)->load_from_string(kSampleMacroVarsCfg,
                                                                    "AFC/AFC_Macro_Vars.cfg");
        AfcTestAccess::configs_loaded(backend) = true;
    }

    static void set_tip_method(AmsBackendAfc& backend, TipMethod method) {
        AfcTestAccess::system_info(backend).tip_method = method;
    }
};
} // namespace helix

// Helper to find action by ID
static const DeviceAction* find_action(const std::vector<DeviceAction>& actions,
                                       const std::string& id) {
    auto it = std::find_if(actions.begin(), actions.end(),
                           [&id](const DeviceAction& a) { return a.id == id; });
    return it != actions.end() ? &(*it) : nullptr;
}

// Helper to find section by ID
static const DeviceSection* find_section(const std::vector<DeviceSection>& sections,
                                         const std::string& id) {
    auto it = std::find_if(sections.begin(), sections.end(),
                           [&id](const DeviceSection& s) { return s.id == id; });
    return it != sections.end() ? &(*it) : nullptr;
}

// =============================================================================
// Device Sections Tests
// =============================================================================

TEST_CASE("Device sections with default tip method (CUT) hide tip_forming",
          "[ams][afc][device_actions][config]") {
    AmsBackendAfc backend(nullptr, nullptr);

    // Default tip_method is CUT, so tip_forming should be filtered out
    auto sections = backend.get_device_sections();

    struct ExpectedSection {
        const char* id;
        const char* label;
        int order;
    };
    const ExpectedSection expected[] = {
        {"toolhead", "Toolhead", 2}, {"hub", "Hub & Cutter", 4}, {"purge", "Purge & Wipe", 6}};
    for (const auto& item : expected) {
        DYNAMIC_SECTION(item.id) {
            const auto* section = find_section(sections, item.id);
            REQUIRE(section != nullptr);
            CHECK(section->label == item.label);
            CHECK(section->display_order == item.order);
        }
    }

    CHECK(find_section(sections, "tip_forming") == nullptr);
    CHECK(find_section(sections, "config") == nullptr);
    for (auto id : {"setup", "speed", "maintenance"}) {
        CAPTURE(id);
        CHECK(find_section(sections, id) != nullptr);
    }
}

TEST_CASE("Device sections show tip_forming when tip_method is TIP_FORM",
          "[ams][afc][device_actions][config]") {
    AmsBackendAfc backend(nullptr, nullptr);
    AmsBackendAfcConfigHelper::set_tip_method(backend, TipMethod::TIP_FORM);

    auto sections = backend.get_device_sections();

    SECTION("tip_forming section visible") {
        auto* tip = find_section(sections, "tip_forming");
        REQUIRE(tip != nullptr);
        CHECK(tip->label == "Tip Forming");
        CHECK(tip->display_order == 5);
    }

    SECTION("other sections still present") {
        CHECK(find_section(sections, "hub") != nullptr);
        CHECK(find_section(sections, "purge") != nullptr);
        CHECK(find_section(sections, "setup") != nullptr);
    }
}

// =============================================================================
// Hub Actions Tests
// =============================================================================

template <typename T>
static const DeviceAction& check_action(const std::vector<DeviceAction>& actions, const char* id,
                                        T expected, const char* section, const char* unit = nullptr) {
    CAPTURE(id);
    const auto* action = find_action(actions, id);
    REQUIRE(action != nullptr);
    CHECK(action->section == section);
    CHECK(action->enabled);
    if (unit) {
        CHECK(action->unit == unit);
    }
    REQUIRE(action->current_value.has_value());
    if constexpr (std::is_same_v<T, bool>) {
        CHECK(action->type == ActionType::TOGGLE);
        CHECK(std::any_cast<bool>(action->current_value) == expected);
    } else {
        CHECK(action->type == ActionType::SLIDER);
        CHECK(std::any_cast<float>(action->current_value) == Catch::Approx(expected));
    }
    return *action;
}

TEST_CASE("Hub actions present when config loaded", "[ams][afc][device_actions][config]") {
    AmsBackendAfc backend(nullptr, nullptr);
    AmsBackendAfcConfigHelper::load_test_configs(backend);
    const auto actions = backend.get_device_actions();

    check_action(actions, "hub_cut_enabled", true, "hub");
    check_action(actions, "hub_cut_dist", 42.5f, "hub", "mm");
    const auto& bowden = check_action(actions, "hub_bowden_length", 450.0f, "hub", "mm");
    CHECK(bowden.min_value == Catch::Approx(100.0f));
    CHECK(bowden.max_value == Catch::Approx(2000.0f));
    check_action(actions, "assisted_retract", false, "hub");
}

TEST_CASE("Hub actions disabled when config not loaded", "[ams][afc][device_actions][config]") {
    AmsBackendAfc backend(nullptr, nullptr);
    const auto actions = backend.get_device_actions();
    for (auto id : {"hub_cut_enabled", "hub_cut_dist", "hub_bowden_length", "assisted_retract"}) {
        DYNAMIC_SECTION(id) {
            const auto* action = find_action(actions, id);
            REQUIRE(action != nullptr);
            CHECK_FALSE(action->enabled);
            CHECK(action->disable_reason == "Loading configuration...");
        }
    }
}

TEST_CASE("Tip forming actions read macro vars", "[ams][afc][device_actions][config]") {
    AmsBackendAfc backend(nullptr, nullptr);
    AmsBackendAfcConfigHelper::load_test_configs(backend);
    AmsBackendAfcConfigHelper::set_tip_method(backend, TipMethod::TIP_FORM);
    const auto actions = backend.get_device_actions();

    check_action(actions, "ramming_volume", 20.0f, "tip_forming");
    const auto& speed = check_action(actions, "unloading_speed_start", 80.0f, "tip_forming", "mm/s");
    CHECK(speed.max_value == Catch::Approx(200.0f));
    check_action(actions, "cooling_tube_length", 15.0f, "tip_forming", "mm");
    check_action(actions, "cooling_tube_retraction", 35.0f, "tip_forming", "mm");
}

TEST_CASE("Purge actions read from AFC config", "[ams][afc][device_actions][config]") {
    AmsBackendAfc backend(nullptr, nullptr);
    AmsBackendAfcConfigHelper::load_test_configs(backend);
    const auto actions = backend.get_device_actions();

    check_action(actions, "purge_enabled", true, "purge");
    const auto& length = check_action(actions, "purge_length", 100.0f, "purge", "mm");
    CHECK(length.max_value == Catch::Approx(200.0f));
    check_action(actions, "brush_enabled", false, "purge");
}

// =============================================================================
// Execute Hub Toggle Tests
// =============================================================================

TEST_CASE("Execute hub toggle modifies config", "[ams][afc][device_actions][config]") {
    AmsBackendAfc backend(nullptr, nullptr);
    AmsBackendAfcConfigHelper::load_test_configs(backend);

    SECTION("toggle hub_cut_enabled to false") {
        auto result = backend.execute_device_action("hub_cut_enabled", std::any(false));
        CHECK(result.success());

        // Verify config was modified
        auto* cfg = AmsBackendAfcConfigHelper::get_afc_config(backend);
        REQUIRE(cfg != nullptr);
        CHECK(cfg->parser().get_bool("AFC_hub Turtle_1", "cut", true) == false);
        CHECK(cfg->has_unsaved_changes());
    }

    SECTION("toggle assisted_retract to true") {
        auto result = backend.execute_device_action("assisted_retract", std::any(true));
        CHECK(result.success());

        auto* cfg = AmsBackendAfcConfigHelper::get_afc_config(backend);
        REQUIRE(cfg != nullptr);
        CHECK(cfg->parser().get_bool("AFC_hub Turtle_1", "assisted_retract", false) == true);
        CHECK(cfg->has_unsaved_changes());
    }
}

// =============================================================================
// Execute Macro Var Slider Tests
// =============================================================================

TEST_CASE("Execute macro var slider modifies config", "[ams][afc][device_actions][config]") {
    AmsBackendAfc backend(nullptr, nullptr);
    AmsBackendAfcConfigHelper::load_test_configs(backend);
    // The tip-forming sliders are offered, and so run, only while tip forming is the method.
    AmsBackendAfcConfigHelper::set_tip_method(backend, TipMethod::TIP_FORM);

    SECTION("change ramming_volume") {
        auto result = backend.execute_device_action("ramming_volume", std::any(45.0f));
        CHECK(result.success());

        auto* cfg = AmsBackendAfcConfigHelper::get_macro_vars_config(backend);
        REQUIRE(cfg != nullptr);
        CHECK(cfg->parser().get_float("gcode_macro AFC_MacroVars", "variable_ramming_volume",
                                      0.0f) == Catch::Approx(45.0f));
        CHECK(cfg->has_unsaved_changes());
    }

    SECTION("purge length writes its key on top of current printer config") {
        PrinterState state;
        MoonrakerClientMock client;
        MoonrakerAPIMock api(client, state);
        const std::string file = "AFC/AFC.cfg";
        const std::string edited = std::string(kSampleAfcCfg) + "# external edit\n";
        api.set_config_files({{file, edited}});
        AmsBackendAfcConfigHelper::load_test_configs(backend, &api);
        auto* cfg = AmsBackendAfcConfigHelper::get_afc_config(backend);
        REQUIRE(backend.execute_device_action("purge_length", std::any(150.0f)).success());
        std::string disk;
        api.transfers().download_file("config", file, [&](const std::string& data) { disk = data; },
                                      {});
        CHECK(disk.find("# external edit") != std::string::npos);
        CHECK(disk.find("purge_length: 150") != std::string::npos);
        CHECK(cfg->parser().get_float("AFC_poop", "purge_length") == Catch::Approx(150.0f));
    }

    SECTION("purge length requires its section in AFC.cfg") {
        auto* cfg = AmsBackendAfcConfigHelper::get_afc_config(backend);
        cfg->load_from_string("[AFC]\npoop: True\n", "AFC/AFC.cfg");
        CHECK(find_action(backend.get_device_actions(), "purge_length") == nullptr);
        CHECK_FALSE(backend.execute_device_action("purge_length", std::any(150.0f)).success());
        CHECK_FALSE(cfg->has_unsaved_changes());
    }

    SECTION("purge_enabled sends G-code (always succeeds without config)") {
        // purge_enabled now uses AFC_TOGGLE_MACRO G-code, not config edits
        auto result = backend.execute_device_action("purge_enabled", std::any(false));
        CHECK(result.success());
    }

    SECTION("brush_enabled sends G-code (always succeeds without config)") {
        // brush_enabled now uses AFC_TOGGLE_MACRO G-code, not config edits
        auto result = backend.execute_device_action("brush_enabled", std::any(true));
        CHECK(result.success());
    }
}

// =============================================================================
// Config Values Match Parser Tests
// =============================================================================

TEST_CASE("Config sections show correct values from parser", "[ams][afc][device_actions][config]") {
    AmsBackendAfc backend(nullptr, nullptr);
    AmsBackendAfcConfigHelper::create_configs(backend);
    // The macro-var SECTION below reads tip forming actions, exposed only
    // while tip forming is the active method.
    AmsBackendAfcConfigHelper::set_tip_method(backend, TipMethod::TIP_FORM);

    // Load custom config with different values
    const char* custom_afc = R"(
[AFC]
poop: False
wipe: True

[AFC_poop]
purge_length: 120

[AFC_hub MyHub]
cut: False
cut_dist: 75.0
afc_bowden_length: 600
assisted_retract: True
)";

    const char* custom_macros = R"(
[gcode_macro AFC_MacroVars]
variable_ramming_volume: 55
variable_unloading_speed_start: 120
variable_cooling_tube_length: 25
variable_cooling_tube_retraction: 40
)";

    AmsBackendAfcConfigHelper::get_afc_config(backend)->load_from_string(custom_afc, "AFC/AFC.cfg");
    AmsBackendAfcConfigHelper::get_macro_vars_config(backend)->load_from_string(
        custom_macros, "AFC/AFC_Macro_Vars.cfg");
    AmsBackendAfcConfigHelper::set_configs_loaded(backend, true);

    auto actions = backend.get_device_actions();

    SECTION("hub values reflect custom config") {
        check_action(actions, "hub_cut_enabled", false, "hub");
        check_action(actions, "hub_cut_dist", 75.0f, "hub", "mm");
        check_action(actions, "hub_bowden_length", 600.0f, "hub", "mm");
        check_action(actions, "assisted_retract", true, "hub");
    }

    SECTION("macro var values reflect custom config") {
        check_action(actions, "ramming_volume", 55.0f, "tip_forming");
        check_action(actions, "unloading_speed_start", 120.0f, "tip_forming", "mm/s");
        check_action(actions, "cooling_tube_length", 25.0f, "tip_forming", "mm");
        check_action(actions, "cooling_tube_retraction", 40.0f, "tip_forming", "mm");
    }

    SECTION("purge values reflect custom AFC config") {
        check_action(actions, "purge_enabled", false, "purge");
        check_action(actions, "purge_length", 120.0f, "purge", "mm");
        check_action(actions, "brush_enabled", true, "purge");
    }
}

// =============================================================================
// Error Handling Tests
// =============================================================================

TEST_CASE("Config actions fail gracefully when config not loaded",
          "[ams][afc][device_actions][config]") {
    AmsBackendAfc backend(nullptr, nullptr);
    // Configs not loaded

    SECTION("hub toggle fails") {
        auto result = backend.execute_device_action("hub_cut_enabled", std::any(true));
        CHECK_FALSE(result.success());
    }

    SECTION("macro var slider fails") {
        auto result = backend.execute_device_action("ramming_volume", std::any(30.0f));
        CHECK_FALSE(result.success());
    }

    SECTION("purge and brush toggles wait for the config that holds their state") {
        // They are offered disabled until it loads, so the gate refuses them.
        CHECK_FALSE(backend.execute_device_action("purge_enabled", std::any(true)).success());
        CHECK_FALSE(backend.execute_device_action("brush_enabled", std::any(false)).success());
    }

    SECTION("purge_length fails without config") {
        auto result = backend.execute_device_action("purge_length", std::any(50.0f));
        CHECK_FALSE(result.success());
    }
}

TEST_CASE("Hub settings respect Klipper include order", "[ams][afc][device_actions][config]") {
    AmsBackendAfc backend(nullptr, nullptr);
    AmsBackendAfcConfigHelper::load_test_configs(backend);
    auto* cfg = AmsBackendAfcConfigHelper::get_afc_config(backend);
    const std::string hub = "[AFC_hub T1]\ncut_dist: 30\n";
    const std::string include = "[include Turtle.cfg]\n";

    SECTION("later include can override a local value") {
        cfg->load_from_string(hub + include, "AFC/AFC.cfg");
        const auto actions = backend.get_device_actions();
        const auto* dist = find_action(actions, "hub_cut_dist");
        REQUIRE(dist != nullptr);
        CHECK_FALSE(dist->enabled);
        CHECK_FALSE(backend.execute_device_action("hub_cut_dist", std::any(42.0f)).success());
        CHECK_FALSE(cfg->has_unsaved_changes());
        CHECK(cfg->parser().serialize() == hub + include);
    }

    SECTION("only the keys defined locally after an include can be edited") {
        cfg->load_from_string(include + hub, "AFC/AFC.cfg");
        const auto actions = backend.get_device_actions();
        const auto* dist = find_action(actions, "hub_cut_dist");
        const auto* cut = find_action(actions, "hub_cut_enabled");
        REQUIRE(dist != nullptr);
        REQUIRE(cut != nullptr);
        CHECK(dist->enabled);
        CHECK_FALSE(cut->enabled);
        CHECK_FALSE(backend.execute_device_action("hub_cut_enabled", std::any(true)).success());
        CHECK_FALSE(cfg->has_unsaved_changes());
        CHECK(backend.execute_device_action("hub_cut_dist", std::any(42.0f)).success());
        CHECK(cfg->parser().get("AFC_hub T1", "cut_dist") == "42");
    }
}

TEST_CASE("Hub slider action modifies config", "[ams][afc][device_actions][config]") {
    AmsBackendAfc backend(nullptr, nullptr);
    AmsBackendAfcConfigHelper::load_test_configs(backend);

    SECTION("change hub_cut_dist") {
        auto result = backend.execute_device_action("hub_cut_dist", std::any(65.0f));
        CHECK(result.success());

        auto* cfg = AmsBackendAfcConfigHelper::get_afc_config(backend);
        REQUIRE(cfg != nullptr);
        CHECK(cfg->parser().get_float("AFC_hub Turtle_1", "cut_dist", 0.0f) ==
              Catch::Approx(65.0f));
        CHECK(cfg->has_unsaved_changes());
    }

    SECTION("change hub_bowden_length") {
        auto result = backend.execute_device_action("hub_bowden_length", std::any(800.0f));
        CHECK(result.success());

        auto* cfg = AmsBackendAfcConfigHelper::get_afc_config(backend);
        REQUIRE(cfg != nullptr);
        CHECK(cfg->parser().get_float("AFC_hub Turtle_1", "afc_bowden_length", 0.0f) ==
              Catch::Approx(800.0f));
        CHECK(cfg->has_unsaved_changes());
    }
}
