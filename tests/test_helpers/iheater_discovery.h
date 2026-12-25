// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "discovery_of_objects.h"

namespace helix::test {
inline PrinterDiscovery iheater_discovery(bool fan_only = false) {
    auto hw = discovery_of({"extruder", "heater_bed", "temperature_sensor iHeater_S",
                            "heater_generic iHeater_H", "heater_generic iHeater_H_1",
                            "gcode_macro M141", "gcode_macro M191", "gcode_macro CHAMBER_VARS",
                            "gcode_macro iHEATER_CONTROL"});
    hw.parse_config_keys(
        {{"gcode_macro CHAMBER_VARS", {{"variable_chamber_target", "0"}}},
         {"gcode_macro M141",
          {{"gcode", fan_only ? "SET_FAN_SPEED FAN=exhaust SPEED={params.S}"
                              : "{% set chamber_target = params.S|int %}\n"
                                "SET_GCODE_VARIABLE MACRO=CHAMBER_VARS VARIABLE=chamber_target "
                                "VALUE={chamber_target}\n"
                                "iHEATER_CONTROL"}}},
         {"gcode_macro iHEATER_CONTROL",
          {{"gcode", "{% set temp = printer['temperature_sensor iHeater_S'].temperature %}\n"
                     "{% set target = printer['gcode_macro CHAMBER_VARS'].chamber_target %}\n"
                     "SET_HEATER_TEMPERATURE HEATER=iHeater_H TARGET={target}\n"
                     "SET_HEATER_TEMPERATURE HEATER=iHeater_H_1 TARGET={target}"}}}});
    return hw;
}
} // namespace helix::test
