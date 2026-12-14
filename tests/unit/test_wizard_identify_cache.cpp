// SPDX-License-Identifier: GPL-3.0-or-later

#include "ui_wizard_printer_identify.h"

#include "../lvgl_ui_test_fixture.h"
#include "../test_helpers/scoped_runtime_config.h"
#include "static_panel_registry.h"

#include "../catch_amalgamated.hpp"

TEST_CASE_METHOD(LVGLUITestFixture, "Printer switch retires cached identification rows",
                 "[wizard][identify_cache]") {
    ScopedRuntimeConfig runtime;
    get_runtime_config()->test_mode = true;
    const bool portrait = GENERATE(false, true);
    CAPTURE(portrait);
    ScopedResolution viewport(lv_display_get_default(), portrait ? 480 : 800, portrait ? 800 : 480);
    auto* system_layer = lv_layer_sys();
    const auto initial = lv_obj_get_child_count(system_layer);

    auto* step = get_wizard_printer_identify_step();
    step->init_subjects();
    auto* page = step->create(test_screen());
    REQUIRE(page != nullptr);
    step->cleanup();
    lv_obj_delete(page);
    REQUIRE(lv_obj_get_child_count(system_layer) > initial);

    for (auto* root : StaticPanelRegistry::instance().destroy_all()) {
        lv_obj_delete(root);
    }
    helix::ui::UpdateQueue::instance().drain_until_empty();
    CHECK(lv_obj_get_child_count(system_layer) == initial);
}
