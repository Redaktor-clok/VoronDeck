// Copyright (C) 2025-2026 356C LLC
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ui_modal.h"

#include "lvgl.h"

#include <spdlog/fmt/fmt.h>

#include <utility>

std::string helix::ui::config_rewrite_message(std::string_view what) {
    const char* tail =
        lv_tr("VoronDeck writes this to printer.cfg and restarts Klipper. The printer will "
              "briefly disconnect.");

    while (!what.empty() && what.back() == ' ') {
        what.remove_suffix(1);
    }
    if (what.empty()) {
        return tail;
    }
    return std::string(what) + " " + tail;
}

lv_obj_t* helix::ui::confirm_config_rewrite(const char* title, std::string_view what,
                                            const char* confirm_text,
                                            helix::SharedCallback<void()> on_confirm,
                                            const ConfirmOptions& options) {
    const std::string message = config_rewrite_message(what);
    return modal_confirm(title, message.c_str(), ModalSeverity::Warning, confirm_text,
                         std::move(on_confirm), options);
}

lv_obj_t* helix::ui::confirm_macro_during_print(const std::string& display_name,
                                                helix::SharedCallback<void()> on_confirm,
                                                const ConfirmOptions& options) {
    const std::string message = fmt::format(
        lv_tr("A print is on the bed. {} may move the toolhead into it. Run it?"), display_name);
    return modal_confirm(lv_tr("Run Macro During Print?"), message.c_str(), ModalSeverity::Warning,
                         lv_tr("Run"), std::move(on_confirm), options);
}
