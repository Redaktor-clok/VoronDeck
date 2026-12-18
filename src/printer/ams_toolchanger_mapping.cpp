// SPDX-License-Identifier: GPL-3.0-or-later
#include "ams_backend_toolchanger.h"
#include "ams_tool_map_sync.h"
#include "i_moonraker_client.h"
#include "moonraker_error.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <limits>

namespace helix {

std::vector<AmsBackendToolChanger::ToolAssignment>
AmsBackendToolChanger::plan_tool_assignment_locked(int tool_number, int slot_index) {
    const auto& map = system_info_.tool_to_slot_map;
    const int holder = tool_number < static_cast<int>(map.size()) ? map[tool_number] : -1;
    if (holder == slot_index) {
        return {};
    }
    const std::string name = tool_names_[slot_index];
    int old_number = -1;
    for (size_t t = 0; t < map.size(); ++t) {
        if (map[t] == slot_index) {
            old_number = static_cast<int>(t);
            break;
        }
    }
    if (holder < 0 || holder >= static_cast<int>(tool_names_.size())) {
        helix::printer::assign_tool_slot(system_info_, tool_number, slot_index);
        return {{name, tool_number}};
    }

    // Assigning onto an occupied number directly makes klipper-toolchanger
    // remove the wrong table entry on a later assignment. Vacate it first.
    int spare = std::max(kSpareToolNumberBase, static_cast<int>(map.size()));
    while (reserved_spare_numbers_.count(spare)) {
        ++spare;
    }
    const std::string holder_name = tool_names_[holder];
    helix::printer::assign_tool_slot(system_info_, tool_number, slot_index);
    if (old_number < 0) {
        // No number to give back: this holder stays parked. Reserve it now,
        // before any status update, so the next plan cannot overwrite it.
        reserved_spare_numbers_.insert(spare);
        return {{holder_name, spare}, {name, tool_number}};
    }
    helix::printer::assign_tool_slot(system_info_, old_number, holder);
    return {{holder_name, spare}, {name, tool_number}, {holder_name, old_number}};
}

AmsError AmsBackendToolChanger::send_tool_assignments(const std::vector<ToolAssignment>& plan,
                                                      std::vector<int> before,
                                                      uint64_t generation) {
    if (tool_commands_.present) {
        return AmsErrorHelper::not_supported("Tool remapping");
    }
    if (plan.empty()) {
        return AmsErrorHelper::success();
    }
    std::string script;
    for (const auto& step : plan) {
        if (!script.empty()) {
            script += '\n';
        }
        script +=
            fmt::format("ASSIGN_TOOL TOOL={} N={}", tool_object_arg(step.tool_name), step.number);
    }
    auto result = execute_gcode(
        script, nullptr,
        [this, before, generation](const MoonrakerError& error) {
            const bool not_sent = error.type == MoonrakerErrorType::QUEUE_FULL ||
                                  error.type == MoonrakerErrorType::NOT_READY ||
                                  error.type == MoonrakerErrorType::PERMISSION_DENIED;
            tool_assignment_failed(generation, before, not_sent);
        },
        /*silent=*/false);
    if (!result.success()) {
        // Synchronous refusal means the script never entered the transport.
        tool_assignment_failed(generation, before, true);
    }
    return result;
}

AmsError AmsBackendToolChanger::can_set_tool_mapping(int tool_number, int slot_index) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return can_set_tool_mapping_locked(tool_number, slot_index);
}

AmsError AmsBackendToolChanger::can_set_tool_mapping_locked(int tool_number, int slot_index) const {
    if (remap_uncertain_) {
        return AmsErrorHelper::busy("refreshing tool mapping");
    }
    const int tool_count = static_cast<int>(tool_names_.size());
    // Keep vacant numbers in the normal range assignable. A changer with gaps
    // can also report a higher T number. Only accept those it actually maps.
    const auto& map = system_info_.tool_to_slot_map;
    if (tool_number < 0 ||
        (tool_number >= tool_count &&
         (tool_number >= kSpareToolNumberBase || tool_number >= static_cast<int>(map.size()) ||
          map[tool_number] < 0))) {
        return AmsErrorHelper::tool_out_of_range(tool_number);
    }
    if (slot_index < 0 || slot_index >= tool_count) {
        return AmsErrorHelper::invalid_slot(lane_noun(), slot_index, tool_count - 1);
    }
    return AmsErrorHelper::success();
}

AmsError AmsBackendToolChanger::set_tool_mapping_impl(int tool_number, int slot_index) {
    std::vector<ToolAssignment> plan;
    std::vector<int> before;
    uint64_t generation;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto err = can_set_tool_mapping_locked(tool_number, slot_index); !err.success()) {
            return err;
        }
        if (tool_commands_.present) {
            return AmsErrorHelper::not_supported("Tool remapping");
        }
        before = system_info_.tool_to_slot_map;
        plan = plan_tool_assignment_locked(tool_number, slot_index);
        generation = ++remap_generation_;
    }
    return send_tool_assignments(plan, std::move(before), generation);
}

std::vector<int> AmsBackendToolChanger::get_tool_mapping() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return system_info_.tool_to_slot_map;
}

AmsError AmsBackendToolChanger::reset_tool_mappings() {
    std::vector<ToolAssignment> plan;
    std::vector<int> before;
    uint64_t generation;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (tool_commands_.present) {
            return AmsErrorHelper::not_supported("Tool remapping");
        }
        if (remap_uncertain_) {
            return AmsErrorHelper::busy("refreshing tool mapping");
        }
        before = system_info_.tool_to_slot_map;
        generation = ++remap_generation_;
        for (int i = 0; i < static_cast<int>(tool_names_.size()); ++i) {
            auto steps = plan_tool_assignment_locked(i, i);
            plan.insert(plan.end(), steps.begin(), steps.end());
        }
    }
    return send_tool_assignments(plan, std::move(before), generation);
}

bool AmsBackendToolChanger::remap_ready() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return tool_commands_.present || !remap_uncertain_;
}

void AmsBackendToolChanger::tool_assignment_failed(uint64_t generation,
                                                   const std::vector<int>& before, bool not_sent) {
    bool query = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation <= verified_remap_generation_) {
            return; // A later authoritative frame or rediscovery superseded it.
        }
        if (not_sent && generation == remap_generation_) {
            system_info_.tool_to_slot_map = before;
            helix::printer::sync_tool_map_from_forward(system_info_, false);
            remap_uncertain_ = false;
        } else {
            // A script can fail after parking a head. Neither the old nor the
            // optimistic table is proof of where the heads now answer.
            remap_uncertain_ = true;
            query = true;
        }
    }
    emit_event(EVENT_STATE_CHANGED);
    if (query) {
        query_tool_mapping();
    }
}

void AmsBackendToolChanger::query_tool_mapping() {
    if (!client_ || tool_commands_.present) {
        return;
    }
    uint64_t generation;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        generation = remap_generation_;
    }
    auto token = lifetime_.token();
    client_->send_jsonrpc(
        "printer.objects.query", {{"objects", {{"toolchanger", nullptr}}}},
        [this, token, generation](const nlohmann::json& response) {
            token.defer("ToolChanger::tool_map_readback", [this, generation, response] {
                if (!response.contains("result") || !response["result"].contains("status") ||
                    !response["result"]["status"].contains("toolchanger")) {
                    return;
                }
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (generation != remap_generation_) {
                        return;
                    }
                    parse_toolchanger_state(response["result"]["status"]["toolchanger"]);
                }
                emit_event(EVENT_STATE_CHANGED);
            });
        });
}

void AmsBackendToolChanger::parse_tool_listing_locked(const nlohmann::json& data) {
    if (tool_commands_.present) {
        return;
    }
    if (data.contains("tool_names")) {
        if (!data["tool_names"].is_array() ||
            !std::all_of(data["tool_names"].begin(), data["tool_names"].end(),
                         [](const auto& name) { return name.is_string(); })) {
            listed_tool_names_.clear();
            return;
        }
        listed_tool_names_ = data["tool_names"].get<std::vector<std::string>>();
    }
    if (!data.contains("tool_numbers") || !data["tool_numbers"].is_array()) {
        return;
    }
    const auto& numbers = data["tool_numbers"];
    // Even an incomplete listing reserves parking numbers against reuse.
    for (const auto& n : numbers) {
        if (n.is_number_integer() && n >= kSpareToolNumberBase &&
            n <= std::numeric_limits<int>::max()) {
            reserved_spare_numbers_.insert(n.get<int>());
        }
    }
    if (listed_tool_names_.empty() || listed_tool_names_.size() != numbers.size()) {
        return;
    }
    std::vector<int> forward(tool_names_.size(), -1);
    std::set<int> seen_slots, seen_numbers;
    std::unordered_map<int, int> reported_slots;
    for (size_t i = 0; i < numbers.size(); ++i) {
        const auto& n = numbers[i];
        if (!n.is_number_integer() || n < 0 || n > std::numeric_limits<int>::max()) {
            return;
        }
        std::string name = listed_tool_names_[i];
        if (name.rfind("tool ", 0) == 0) {
            name.erase(0, 5);
        }
        const int slot = find_slot_for_tool(name);
        const int number = n.get<int>();
        if (slot < 0 || !seen_slots.insert(slot).second || !seen_numbers.insert(number).second) {
            return;
        }
        reported_slots[number] = slot;
        if (number < kSpareToolNumberBase) {
            if (number >= static_cast<int>(forward.size())) {
                forward.resize(number + 1, -1);
            }
            forward[number] = slot;
        }
    }
    reported_tool_slots_ = std::move(reported_slots);
    system_info_.tool_to_slot_map = std::move(forward);
    helix::printer::sync_tool_map_from_forward(system_info_, false);
    remap_uncertain_ = false;
    verified_remap_generation_ = ++remap_generation_;
    if (!tool_sensor_.present && system_info_.current_tool >= 0) {
        const int tool = system_info_.current_tool;
        const auto seated = reported_tool_slots_.find(tool);
        system_info_.current_slot = seated == reported_tool_slots_.end() ? -1 : seated->second;
        refresh_slot_statuses_locked();
    }
}

} // namespace helix
