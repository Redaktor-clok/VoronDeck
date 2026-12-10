// SPDX-License-Identifier: GPL-3.0-or-later
#include "../lvgl_test_fixture.h"
#include "print_start_checks.h"

#include "../catch_amalgamated.hpp"

using namespace helix;

TEST_CASE_METHOD(LVGLTestFixture, "Toolchanger shared-lane gate judges only remaps actually sent",
                 "[print-start][gate-pipeline][toolchanger-swap]") {
    PrintStartContext ctx;
    ctx.lane_answers_to_one_tool = true;
    ctx.tools_used = {0, 1};
    ctx.routed_tool_lanes = {0, 1, 2};
    ToolMapping pick;
    pick.tool_index = 0;
    pick.mapped_slot = 1;
    pick.mapped_backend = 0;
    pick.is_auto = false;
    pick.user_picked = true;
    ctx.mappings = {pick};

    SECTION("uncertain tool table blocks start until readback") {
        ctx.tool_remap_ready = false;
        CHECK(gate_shared_lane_remap(ctx).verdict == CheckResult::Verdict::Block);
        ctx.lane_answers_to_one_tool = false;
        CHECK(gate_shared_lane_remap(ctx).verdict == CheckResult::Verdict::Pass);
    }
    SECTION("explicit pick collides with an unpicked tool's firmware lane") {
        const auto conflict = shared_lane_in(ctx);
        REQUIRE(conflict);
        CHECK(conflict->lane == 1);
        CHECK(conflict->first_tool == 0);
        CHECK(conflict->second_tool == 1);
        const auto result = gate_shared_lane_remap(ctx);
        CHECK(result.verdict == CheckResult::Verdict::Block);
        CHECK(result.proceed_label.empty());
    }
    SECTION("complete swap is valid") {
        auto second = pick;
        second.tool_index = 1;
        second.mapped_slot = 0;
        ctx.mappings.push_back(second);
        CHECK_FALSE(shared_lane_in(ctx));
    }
    SECTION("unused tool does not conflict") {
        ctx.tools_used = {0};
        CHECK_FALSE(shared_lane_in(ctx));
    }
    SECTION("color match is sent even without a manual pick") {
        ctx.mappings[0].user_picked = false;
        ctx.mappings[0].reason = ToolMapping::MatchReason::COLOR_MATCH;
        CHECK(shared_lane_in(ctx).has_value());
    }
    SECTION("free-lane guess and stale display remap do not change the printer") {
        ctx.mappings[0].user_picked = false;
        ctx.mappings[0].reason = ToolMapping::MatchReason::FREE_LANE_FALLBACK;
        ctx.effective_remap = {{0, 1}};
        CHECK_FALSE(shared_lane_in(ctx));
    }
    SECTION("Auto follows current routing even when a lane value remains") {
        ctx.mappings[0].is_auto = true;
        CHECK_FALSE(shared_lane_in(ctx));
    }
    SECTION("pending restore's unchanged row is sent") {
        ctx.mappings[0].user_picked = false;
        ctx.mappings[0].reason = ToolMapping::MatchReason::FIRMWARE_MAPPING;
        ctx.pending_tool_lanes = {1, 0, 2};
        CHECK(shared_lane_in(ctx).has_value());
        // A pending record for another backend does not send this row.
        ctx.pending_backend_index = 1;
        CHECK_FALSE(shared_lane_in(ctx));
        ctx.pending_backend_index = -1;
        ctx.mappings[0].mapped_backend = -1;
        CHECK_FALSE(shared_lane_in(ctx));
    }
    SECTION("other backend's row is not sent by the selected backend") {
        ctx.mappings[0].mapped_backend = 1;
        CHECK_FALSE(shared_lane_in(ctx));
        ctx.remap_backend_index = 1;
        CHECK(shared_lane_in(ctx).has_value());
    }
    SECTION("legacy unspecified backend is primary") {
        ctx.mappings[0].mapped_backend = -1;
        CHECK(shared_lane_in(ctx).has_value());
    }
    SECTION("multiplexed AMS and rewrite-only changers permit shared lanes") {
        ctx.lane_answers_to_one_tool = false;
        CHECK_FALSE(shared_lane_in(ctx));
    }
}
