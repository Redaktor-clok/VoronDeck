// Copyright (C) 2025-2026 356C LLC
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ui_nav_manager.h"
#include "ui_overlay_temp_graph.h"
#include "ui_swatch.h"
#include "ui_update_queue.h"

#include "../lvgl_ui_test_fixture.h"
#include "static_panel_registry.h"

#include <array>

#include "../catch_amalgamated.hpp"

namespace {

class TempGraphSwatchFixture : public LVGLUITestFixture {
  protected:
    TempGraphSwatchFixture() {
        for (auto& p : panels_)
            p = lv_obj_create(lv_screen_active());
        NavigationManager::instance().set_panels(panels_.data());
    }

    ~TempGraphSwatchFixture() override {
        StaticPanelRegistry::instance().destroy_all();
        settle();
    }

    void settle() {
        for (int i = 0; i < 5; ++i) {
            helix::ui::UpdateQueue::instance().drain();
            process_lvgl(50);
        }
    }

    std::array<lv_obj_t*, kUiPanelCount> panels_{};
};

} // namespace

TEST_CASE_METHOD(TempGraphSwatchFixture, "Temp graph series chips paint their dot as a swatch",
                 "[temp_graph][swatch]") {
    auto& overlay = get_global_temp_graph_overlay();
    overlay.open(TempGraphOverlay::Mode::Nozzle, lv_screen_active());
    settle();
    REQUIRE(overlay.get_root() != nullptr);
    lv_obj_t* chip_row = lv_obj_find_by_name(overlay.get_root(), "chip_row");
    REQUIRE(chip_row != nullptr);
    const uint32_t chips = lv_obj_get_child_count(chip_row);
    REQUIRE(chips > 0);
    for (uint32_t i = 0; i < chips; ++i) {
        INFO("chip " << i);
        lv_obj_t* dot = lv_obj_get_child(lv_obj_get_child(chip_row, static_cast<int32_t>(i)), 0);
        REQUIRE(dot != nullptr);
        CHECK(helix::ui::has_swatch_paint(dot));
        CHECK(lv_obj_get_style_radius(dot, LV_PART_MAIN) == LV_RADIUS_CIRCLE);
        CHECK(helix::ui::swatch_paint_colors(dot).size() == 1);
    }
    auto& nav = NavigationManager::instance();
    REQUIRE(overlay.is_visible());
    SECTION("Back") {
        nav.go_back();
    }
    SECTION("Home") {
        nav.request_panel(helix::PanelId::Home, NavigationManager::SwitchDispatch::Inline);
        CHECK_FALSE(overlay.is_visible());
    }
    settle();
    CHECK(overlay.get_root() == nullptr);
}
