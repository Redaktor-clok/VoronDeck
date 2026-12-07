// Copyright (C) 2025-2026 356C LLC
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ui_ams_detail.h"
#include "ui_ams_slot.h"
#include "ui_filament_path_canvas.h"
#include "ui_filament_path_internal.h"
#include "ui_toolhead_badge.h"

#include "theme_manager.h"

namespace helix::ui {
namespace {

// Spacing between lane centers must fit both the drawn head and the label anchored
// to its lower right. Keep room past the last center for that label's far edge.
int32_t parallel_pitch(const fpath::FilamentPathData& data, int32_t pitch, int32_t& right_edge) {
    const auto glyph =
        fpath::toolhead_glyph_bounds(0, 0, LV_MAX(6, data.theme.extruder_scale * 2 / 3));
    const auto look = tool_badge_look();
    const int32_t gap = theme_manager_get_spacing("space_xs");
    pitch = std::max<int32_t>(pitch, glyph.right - glyph.left + 1 + gap);
    int32_t previous_right = 0;
    for (int i = 0; i < data.slot_count; ++i) {
        char label[16];
        const int tool = data.mapped_tool[i] >= 0 ? data.mapped_tool[i] : i;
        fpath::format_tool_badge_label(&data, i, tool, label, sizeof(label));
        const auto badge =
            toolhead_badge_rect(glyph, tool_badge_width(look, label), look.height, look.inset);
        if (i > 0)
            pitch = std::max<int32_t>(pitch, previous_right - badge.x1 + 1 + gap);
        previous_right = badge.x2;
        right_edge = std::max<int32_t>(right_edge, std::max<int32_t>(glyph.right, badge.x2) + 1);
    }
    return pitch;
}

void set_path_extent(lv_obj_t* canvas, int32_t width) {
    auto* viewport = lv_obj_get_parent(canvas);
    if (lv_obj_get_style_min_width(canvas, LV_PART_MAIN) == width)
        return;
    lv_obj_set_style_min_width(canvas, width, LV_PART_MAIN);
    lv_obj_set_scrollable(viewport, width > 0);
    lv_obj_set_overflow_visible(viewport, width == 0);
    if (width > 0) {
        lv_obj_set_scroll_dir(viewport, LV_DIR_HOR);
        lv_obj_set_style_flex_cross_place(viewport, LV_FLEX_ALIGN_START, LV_PART_MAIN);
    } else {
        lv_obj_scroll_to_x(viewport, 0, LV_ANIM_OFF);
        lv_obj_set_style_flex_cross_place(viewport, LV_FLEX_ALIGN_CENTER, LV_PART_MAIN);
    }
}

} // namespace

void ams_detail_layout_path(lv_obj_t* canvas, lv_obj_t* slot_grid) {
    const auto* data = fpath::get_data(canvas);
    if (!slot_grid || !data)
        return;
    const int slot_count = data->slot_count;
    const bool parallel = data->topology == static_cast<int>(PathTopology::PARALLEL);
    // Still set slot_width/overlap as fallback for get_slot_x() computed positions
    lv_obj_t* slot_area = lv_obj_get_parent(slot_grid);
    lv_obj_update_layout(slot_area);
    int32_t available_width = lv_obj_get_content_width(slot_area);
    auto layout = helix::ui::ams_detail_slot_layout(available_width, slot_count);
    const bool simple = lv_obj_get_child_count(slot_grid) > 0 &&
                        ui_ams_slot_is_simple(lv_obj_get_child(slot_grid, 0));
    if (simple)
        layout = calculate_ams_ring_layout(available_width, slot_count);
    const bool wrapped = simple && layout.slot_width * slot_count > available_width;
    // A wrapped spool grid is a list above a separate routing schematic.
    // Its repeated column coordinates must not collapse different lanes together.
    ui_filament_path_canvas_set_slot_grid(canvas, wrapped ? nullptr : slot_grid);
    if (wrapped) {
        int32_t pitch = available_width / std::max(1, slot_count);
        int32_t right_edge = 0;
        if (parallel)
            pitch = parallel_pitch(*data, pitch, right_edge);
        const int32_t width = (slot_count - 1) * pitch + pitch / 2 + right_edge;
        set_path_extent(
            canvas,
            parallel && width > lv_obj_get_content_width(lv_obj_get_parent(canvas)) ? width : 0);
        // The canvas keeps a 20px slot width minimum; overlap preserves a narrower pitch.
        layout = {std::max<int32_t>(20, pitch), std::max<int32_t>(0, 20 - pitch), 0};
        ui_filament_path_canvas_set_lane_entry(canvas, 0);
        // Start the separate schematic exactly below the scroll viewport.
        // Account for the unit card's padding and flex gap instead of adding
        // another fixed gap that steals the portrait action pane's height.
        auto* path = lv_obj_get_parent(canvas);
        lv_obj_remove_local_style_prop(path, LV_STYLE_MARGIN_TOP, LV_PART_MAIN);
        lv_obj_update_layout(path);
        lv_area_t viewport_bounds, path_bounds;
        lv_obj_get_coords(slot_area, &viewport_bounds);
        lv_obj_get_coords(path, &path_bounds);
        const int32_t margin = lv_obj_get_style_margin_top(path, LV_PART_MAIN) +
                               viewport_bounds.y2 + 1 - path_bounds.y1;
        lv_obj_set_style_margin_top(path, margin, LV_PART_MAIN);
    } else {
        set_path_extent(canvas, 0);
        lv_obj_remove_local_style_prop(lv_obj_get_parent(canvas), LV_STYLE_MARGIN_TOP,
                                       LV_PART_MAIN);
        helix::ui::ams_detail_sync_lane_entry(canvas, slot_grid);
    }
    ui_filament_path_canvas_set_slot_width(canvas, layout.slot_width);
    ui_filament_path_canvas_set_slot_overlap(canvas, layout.overlap);
}

} // namespace helix::ui
