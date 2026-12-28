// Copyright (C) 2025-2026 356C LLC
// SPDX-License-Identifier: GPL-3.0-or-later

#include "../test_helpers/print_start_collector_test_access.h"
#include "print_start_profile.h"

#include <string>

#include "../catch_amalgamated.hpp"

using helix::PrintStartPhase;

// ============================================================================
// Line classifiers under test: the collector's universal markers and the
// response patterns of the shipped default profile.
// ============================================================================

namespace {

bool is_print_start(const std::string& line) {
    return PrintStartCollectorTestAccess::is_print_start_marker(line);
}

bool is_completion(const std::string& line) {
    return PrintStartCollectorTestAccess::is_completion_marker(line);
}

bool is_respond_completion(const std::string& line) {
    return PrintStartCollectorTestAccess::is_respond_completion(line);
}

/// The phase the default profile reads out of a G-code response, IDLE if none.
PrintStartPhase default_phase(const std::string& line) {
    static const auto profile = PrintStartProfile::load_default();
    PrintStartProfile::MatchResult result;
    return profile->try_match_pattern(line, result) ? result.phase : PrintStartPhase::IDLE;
}

} // namespace

// ============================================================================
// Universal markers
// ============================================================================

struct MarkerRow {
    const char* line;
    bool expected;
};

TEST_CASE("PrintStart: the PRINT_START marker names the macro, any case, nothing else",
          "[core][print][marker]") {
    const MarkerRow rows[] = {
        {"PRINT_START", true},
        {"START_PRINT", true},
        {"_PRINT_START", true},
        {"print_start", true},
        {"Calling PRINT_START with args", true},
        {"START_PRINT BED_TEMP=60 EXTRUDER_TEMP=200", true},
        {"PRINT_START BED=60 EXTRUDER=200 CHAMBER=35", true},
        {"START_PRINT BED_TEMP=110 EXTRUDER_TEMP=250 CHAMBER_TEMP=45", true},
        {"RESPOND MSG=\"START_PRINT\"", true},
        {"PRINTS_TART", false},
        {"G28", false},
        {"", false},
        // A RESPOND message saying the print started is not the macro.
        {"Print started!", false},
        {"PRINT STARTED", false},
        {"print starting", false},
    };
    for (const auto& r : rows) {
        INFO(r.line);
        CHECK(is_print_start(r.line) == r.expected);
    }
}

TEST_CASE("PrintStart: the completion marker is layer 1 only", "[core][print][completion]") {
    const MarkerRow rows[] = {
        {"SET_PRINT_STATS_INFO CURRENT_LAYER=1", true},
        {"LAYER: 1", true},
        {"LAYER:1", true},
        {";LAYER:1", true},
        {"First layer starting", true},
        {"LAYER: 2", false},
        {"LAYER:10", false},
        {"LAYER:100", false},
        {"SET_PRINT_STATS_INFO", false}, // no CURRENT_LAYER
        {"status_printing", false},
    };
    for (const auto& r : rows) {
        INFO(r.line);
        CHECK(is_completion(r.line) == r.expected);
    }
}

TEST_CASE("PrintStart: RESPOND completion needs print and start as words",
          "[core][print][respond]") {
    const MarkerRow rows[] = {
        {"// Print started!", true},
        {"Print Started", true},
        {"PRINT STARTING", true},
        {"Print Start Complete", true},
        {"print started", true},
        {"Starting print", true},
        {"starting print now", true},
        {"Started print successfully", true},
        {"Print started!", true},
        {"PRINT STARTED", true},
        {"print starting", true},
        // Word boundaries: "Printing", "restart" and "print_start" are not the words.
        {"Printing layer 5", false},
        {"restart print", false},
        {"print_start phase", false},
        {"PRINT_START BED=60 EXTRUDER=200", false},
        {"START_PRINT BED=60", false},
        {"_PRINT_START", false},
        {"Starting temperature check", false},
        {"print complete", false},
        {"start heating the print bed", false},
        // Noise must not end a pre-print the timeout would otherwise close.
        {"", false},
        {"ok", false},
        {"T:200.0 /200.0 B:60.0 /60.0", false},
        {"echo: M190 S60", false},
        // A host prompt offering to start the print is not a print that started
        // (Z-Mod's material picker footer arrives before any print exists).
        {"// action:prompt_footer_button Start print|PRINT_ZCOLOR LEVELING=0 "
         "FILENAME=\"Button_PETG_6m32s.gcode\" ALLOWED_TOOL_COUNT=1",
         false},
        {"// action:prompt_button Start print|START_PRINT", false},
        {"// action:prompt_text Print starting soon", false},
        {"  // action:prompt_begin Start print?", false},
        // An action line that is not a prompt still carries a message.
        {"// action:notification Print started", true},
    };
    for (const auto& r : rows) {
        INFO(r.line);
        CHECK(is_respond_completion(r.line) == r.expected);
    }
}

// ============================================================================
// The default profile's response patterns
// ============================================================================

TEST_CASE("PrintStart: default profile reads each phase from real and generic lines",
          "[core][print][default_profile]") {
    struct Row {
        const char* line;
        PrintStartPhase expected;
    };
    // Lines from Voron V2 and AD5M Pro START_PRINT macros, their display text,
    // and generic wording; IDLE rows must name no phase.
    const Row rows[] = {
        {"G28", PrintStartPhase::HOMING},
        {"G28 X Y Z", PrintStartPhase::HOMING},
        {"G28 Z", PrintStartPhase::HOMING},
        {"Homing axes", PrintStartPhase::HOMING},
        {"Home All Axes", PrintStartPhase::HOMING},
        {"// homing started", PrintStartPhase::HOMING},
        {"SET_DISPLAY_TEXT MSG=\"Homing\"", PrintStartPhase::HOMING},
        {"_PRINT_STATUS S=\"HOMING...\"", PrintStartPhase::HOMING},
        {"M190 S60", PrintStartPhase::HEATING_BED},
        {"M140 S60", PrintStartPhase::HEATING_BED},
        {"Heating bed to 60", PrintStartPhase::HEATING_BED},
        {"Heat Bed", PrintStartPhase::HEATING_BED},
        {"BED_TEMP=60", PrintStartPhase::HEATING_BED},
        {"bed heating", PrintStartPhase::HEATING_BED},
        {"M190 S110", PrintStartPhase::HEATING_BED},
        {"M104 S200", PrintStartPhase::HEATING_NOZZLE},
        {"M109 S200", PrintStartPhase::HEATING_NOZZLE},
        {"M104 S150", PrintStartPhase::HEATING_NOZZLE},
        {"Heating nozzle to 200", PrintStartPhase::HEATING_NOZZLE},
        {"Heating hotend", PrintStartPhase::HEATING_NOZZLE},
        {"Heating extruder", PrintStartPhase::HEATING_NOZZLE},
        {"EXTRUDER_TEMP=200", PrintStartPhase::HEATING_NOZZLE},
        {"SET_DISPLAY_TEXT MSG=\"Heating extruder and bed for probing\"",
         PrintStartPhase::HEATING_NOZZLE},
        {"M109 S250", PrintStartPhase::HEATING_NOZZLE},
        // Klipper does not echo a macro's commands, so a macro-driven QGL is legible
        // only through its display text and QGL's own console report.
        {"QUAD_GANTRY_LEVEL", PrintStartPhase::QGL},
        {"quad gantry level", PrintStartPhase::QGL},
        {"Running QGL", PrintStartPhase::QGL},
        {"Leveling gantry", PrintStartPhase::QGL},
        {"Levelling gantry...", PrintStartPhase::QGL},
        {"Gantry leveling", PrintStartPhase::QGL},
        {"// Gantry-relative probe points:\n// 0: 6.137500 1: 5.125000", PrintStartPhase::QGL},
        {"SET_DISPLAY_TEXT MSG=\"Leveling gantry\"", PrintStartPhase::QGL},
        {"Z_TILT_ADJUST", PrintStartPhase::Z_TILT},
        {"z_tilt_adjust", PrintStartPhase::Z_TILT},
        {"z tilt adjust", PrintStartPhase::Z_TILT},
        {"Z-tilt", PrintStartPhase::Z_TILT},
        {"Running Z tilt...", PrintStartPhase::Z_TILT},
        // motors-sync announces a sync through respond_info, with or without the "// ".
        {"// Motors synchronization started", PrintStartPhase::MOTOR_SYNC},
        {"Motors synchronization started", PrintStartPhase::MOTOR_SYNC},
        {"BED_MESH_CALIBRATE", PrintStartPhase::BED_MESH},
        {"BED_MESH_PROFILE LOAD=default", PrintStartPhase::BED_MESH},
        {"Loading bed mesh", PrintStartPhase::BED_MESH},
        {"mesh loading", PrintStartPhase::BED_MESH},
        {"BED_MESH_CALIBRATE PROFILE=adaptive ADAPTIVE=1", PrintStartPhase::BED_MESH},
        {"SET_DISPLAY_TEXT MSG=\"Performing bed mesh calibration\"", PrintStartPhase::BED_MESH},
        {"Performing bed mesh calibration", PrintStartPhase::BED_MESH},
        {"_KAMP_BED_MESH_CALIBRATE", PrintStartPhase::BED_MESH},
        {"BED_MESH_CALIBRATE mesh_min=-100,-100 mesh_max=100,100", PrintStartPhase::BED_MESH},
        {"BED_MESH_PROFILE LOAD=auto", PrintStartPhase::BED_MESH},
        {"CLEAN_NOZZLE", PrintStartPhase::CLEANING},
        {"NOZZLE_CLEAN", PrintStartPhase::CLEANING},
        {"WIPE_NOZZLE", PrintStartPhase::CLEANING},
        {"nozzle wipe", PrintStartPhase::CLEANING},
        {"clean nozzle", PrintStartPhase::CLEANING},
        {"clean_nozzle", PrintStartPhase::CLEANING},
        {"SET_DISPLAY_TEXT MSG=\"Cleaning nozzle\"", PrintStartPhase::CLEANING},
        {"PURGE_LINE", PrintStartPhase::PURGING},
        {"VORON_PURGE", PrintStartPhase::PURGING},
        {"LINE_PURGE", PrintStartPhase::PURGING},
        {"Prime Line", PrintStartPhase::PURGING},
        {"PrimeLine", PrintStartPhase::PURGING},
        {"Priming extruder", PrintStartPhase::PURGING},
        {"KAMP_ADAPTIVE_PURGE", PrintStartPhase::PURGING},
        {"purge line done", PrintStartPhase::PURGING},
        {"SET_DISPLAY_TEXT MSG=\"Purging\"", PrintStartPhase::PURGING},
        {"Purging", PrintStartPhase::PURGING},
        {"_LINE_PURGE", PrintStartPhase::PURGING},
        // QGL and Z_TILT_ADJUST share Klipper's adjust/retry report, so it names neither.
        // SYNC_MOTORS RESTORE_SYNC=1 only reapplies stored offsets: not a sync.
        // Setting a heater to 0 is cooling, and wording that names no phase is noise.
        {"G29", PrintStartPhase::IDLE},
        {"M104", PrintStartPhase::IDLE},
        {"M140 S0", PrintStartPhase::IDLE},
        {"SET_DISPLAY_TEXT MSG=\"Heating for print\"", PrintStartPhase::IDLE},
        {"M104 S0", PrintStartPhase::IDLE},
        {"// Making the following Z adjustments:\n// stepper_z = -1.002280", PrintStartPhase::IDLE},
        {"// Retries: 0/5 Probed points range: 1.742500 tolerance: 0.010000",
         PrintStartPhase::IDLE},
        {"Leveling 3/9", PrintStartPhase::IDLE},
        {"SYNC_MOTORS RESTORE_SYNC=1", PrintStartPhase::IDLE},
        {"// Motors sync position already restored or nothing to restore", PrintStartPhase::IDLE},
        {"// x-Initial magnitude: 2045", PrintStartPhase::IDLE},
        {"// x-Motors adjusted by 3/16 step, magnitude 2045 --> 120", PrintStartPhase::IDLE},
        {"BED_MESH_CLEAR", PrintStartPhase::IDLE},
        {"AFC_Poop: purge_length=100", PrintStartPhase::IDLE},
        {"_PRINT_STATUS S=\"HEATING...\"", PrintStartPhase::IDLE},
        {"_PRINT_STATUS S=\"MESH CHECKING...\"", PrintStartPhase::IDLE},
        {"ok", PrintStartPhase::IDLE},
        {"// Klipper state: Ready", PrintStartPhase::IDLE},
        {"T:210.5 /210.0 B:60.2 /60.0", PrintStartPhase::IDLE},
        {"echo: Command completed", PrintStartPhase::IDLE},
        {"TOOLHEAD_PARK_MACRO", PrintStartPhase::IDLE},
        {"SET_LED LED=nozzle RED=1", PrintStartPhase::IDLE},
        {"M141 S45", PrintStartPhase::IDLE},
        {"AFC_PARK", PrintStartPhase::IDLE},
        {"SMART_PARK", PrintStartPhase::IDLE},
        {"TOOLCHANGE TOOL=0", PrintStartPhase::IDLE},
        {"SET_AFC_TOOLCHANGES TOOLCHANGES=0", PrintStartPhase::IDLE},
        {"status_printing", PrintStartPhase::IDLE},
        {"status_busy", PrintStartPhase::IDLE},
        {"status_ready", PrintStartPhase::IDLE},
    };
    for (const auto& r : rows) {
        INFO(r.line);
        CHECK(default_phase(r.line) == r.expected);
    }
}
