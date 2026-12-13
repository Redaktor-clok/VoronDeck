// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file test_macro_run_decision.cpp
 * @brief decide_macro_run(): how a macro click proceeds
 *
 * The pure rule four surfaces share (macro panel, favorite-macro widget,
 * filament router, quick buttons). Each caller maps the returned action onto
 * its own dialogs and lifetime handling; these tests pin the rule itself,
 * expressed through each caller's request shape.
 */

#include "macro_executor.h"

#include <initializer_list>
#include <map>
#include <string>
#include <vector>

#include "../catch_amalgamated.hpp"

using helix::CachedMacroInfo;
using helix::decide_macro_run;
using helix::MacroParam;
using helix::MacroParamKnowledge;
using helix::MacroRunAction;
using helix::MacroRunRequest;

namespace {

CachedMacroInfo no_params() {
    CachedMacroInfo cached;
    cached.knowledge = MacroParamKnowledge::KNOWN_NO_PARAMS;
    return cached;
}

CachedMacroInfo unknown_params() {
    return CachedMacroInfo{}; // default knowledge is UNKNOWN
}

CachedMacroInfo params(std::initializer_list<std::string> names) {
    CachedMacroInfo cached;
    cached.knowledge = MacroParamKnowledge::KNOWN_PARAMS;
    for (const std::string& name : names) {
        MacroParam param;
        param.name = name;
        cached.params.push_back(param);
    }
    return cached;
}

/// MacrosPanel: always willing to prompt; the Safety toggle gates a plain run.
MacroRunRequest panel_click(bool dangerous, bool safety_setting) {
    MacroRunRequest req;
    req.dangerous = dangerous;
    req.confirm_plain_run = safety_setting;
    return req;
}

/// MacrosPanel after the dangerous-macro dialog's Run button.
MacroRunRequest panel_after_dangerous(bool safety_setting) {
    MacroRunRequest req = panel_click(true, safety_setting);
    req.dangerous_confirmed = true;
    return req;
}

/// FavoriteMacroWidget first tap. The per-widget "Require Confirmation?"
/// opt-out clears both the param modal and the plain-run confirm.
MacroRunRequest widget_click(bool dangerous, bool require_confirmation, bool safety_setting) {
    MacroRunRequest req;
    req.dangerous = dangerous;
    req.prompt_for_params = require_confirmation;
    req.confirm_plain_run = require_confirmation && safety_setting;
    return req;
}

/// FavoriteMacroWidget after the dangerous dialog: require_confirmation_ and
/// the Safety toggle no longer apply.
MacroRunRequest widget_after_dangerous() {
    MacroRunRequest req;
    req.dangerous = true;
    req.dangerous_confirmed = true;
    return req;
}

/// Filament router: never dangerous, never plain-confirmed; the prefill comes
/// from the printer's live state.
MacroRunRequest router_click(bool suppress, std::map<std::string, std::string> known = {}) {
    MacroRunRequest req;
    req.prompt_for_params = !suppress;
    req.known_values = std::move(known);
    return req;
}

/// Quick buttons: no param modal ever; the Safety toggle is the only gate.
MacroRunRequest quick_button(bool safety_setting) {
    MacroRunRequest req;
    req.prompt_for_params = false;
    req.confirm_plain_run = safety_setting;
    return req;
}

/// A caller's request with the per-macro saved defaults applied: the record's
/// values ride along, and its ask_for_params flag ANDs into the caller's own
/// willingness to prompt.
MacroRunRequest with_saved(MacroRunRequest req, bool ask,
                           std::map<std::string, std::string> values = {}) {
    req.prompt_for_params = req.prompt_for_params && ask;
    req.saved_values = std::move(values);
    return req;
}

using Action = MacroRunAction;
using Values = std::map<std::string, std::string>;

void check_run(const CachedMacroInfo& info, const MacroRunRequest& request, Action action,
               const Values& expected = {}) {
    CAPTURE(request.dangerous, request.confirm_plain_run, request.prompt_for_params,
            request.job_holds_machine, request.print_control, request.known_values,
            request.saved_values, expected);
    auto decision = decide_macro_run(info, request);
    CHECK(decision.action == action);
    CHECK(decision.params == expected);
}

} // namespace

TEST_CASE("a dangerous macro confirms before any surface dispatches", "[macro][run_decision]") {
    const auto temp = params({"TEMP"});
    for (const auto& info : {no_params(), temp, unknown_params()}) {
        check_run(info, panel_click(true, false), Action::ConfirmDangerous);
        check_run(info, panel_click(true, true), Action::ConfirmDangerous);
        check_run(info, widget_click(true, false, false), Action::ConfirmDangerous);
    }
    auto full = router_click(false, {{"TEMP", "210"}});
    full.dangerous = true;
    check_run(temp, full, Action::ConfirmDangerous);
    check_run(temp, with_saved(panel_click(true, false), false, {{"TEMP", "210"}}),
              Action::ConfirmDangerous);
    check_run(no_params(), panel_after_dangerous(true), Action::Run);
    check_run(no_params(), widget_after_dangerous(), Action::Run);
    check_run(temp, widget_after_dangerous(), Action::Prompt);
    check_run(unknown_params(), widget_after_dangerous(), Action::PromptUnknown);
}

TEST_CASE("each surface honors its confirmation settings", "[macro][run_decision]") {
    const auto temp = params({"TEMP"});
    const Values preset{{"TEMP", "210"}};
    for (bool safety : {false, true}) {
        CAPTURE(safety);
        const auto plain = safety ? Action::ConfirmRun : Action::Run;
        check_run(no_params(), panel_click(false, safety), plain);
        check_run(temp, panel_click(false, safety), Action::Prompt);
        check_run(no_params(), widget_click(false, true, safety), plain);
        check_run(temp, widget_click(false, true, safety), Action::Prompt);
        check_run(unknown_params(), widget_click(false, true, safety), Action::PromptUnknown);
        for (const auto& info : {no_params(), temp, unknown_params()}) {
            check_run(info, widget_click(false, false, safety), Action::Run);
            check_run(info, quick_button(safety), plain);
        }
        check_run(temp, with_saved(widget_click(false, false, safety), true, preset), Action::Run,
                  preset);
    }
    check_run(temp, router_click(true), Action::Run);
    check_run(temp, with_saved(quick_button(false), true, preset), Action::Run, preset);
}

TEST_CASE("declared parameters filter computed and saved values", "[macro][run_decision]") {
    const auto temp = params({"TEMP"});
    const auto both = params({"TEMP", "SPEED"});
    const Values partial{{"TEMP", "210"}};
    const Values full{{"TEMP", "210"}, {"SPEED", "50"}};
    const Values extra{{"TEMP", "210"}, {"PURGE", "1"}};
    const auto panel = panel_click(false, false);

    SECTION("computed values complete a run only when they cover every declared parameter") {
        for (bool suppress : {false, true}) {
            check_run(both, router_click(suppress, full), Action::Run, full);
        }
        check_run(both, router_click(false, partial), Action::Prompt, partial);
        check_run(both, router_click(false, extra), Action::Prompt, partial);
        check_run(temp, router_click(false, {{"PURGE", "1"}}), Action::Prompt);
    }
    SECTION("saved values prefill a prompt even if every parameter has a saved value") {
        check_run(both, with_saved(panel, true, full), Action::Prompt, full);
        check_run(temp, with_saved(panel, true, extra), Action::Prompt, partial);
        check_run(temp, with_saved(panel, true), Action::Prompt);
    }
    SECTION("the printer's computed value wins wherever both sources name it") {
        const Values live{{"TEMP", "215"}, {"SPEED", "50"}};
        check_run(both, with_saved(router_click(false, {{"TEMP", "215"}}), true, full),
                  Action::Prompt, live);
        check_run(both, with_saved(router_click(false, live), true, partial), Action::Run, live);
        check_run(params({"LENGTH", "TEMP"}),
                  with_saved(router_click(false, {{"TEMP", "250"}}), false,
                             {{"LENGTH", "100"}, {"TEMP", "200"}}),
                  Action::Run, {{"LENGTH", "100"}, {"TEMP", "250"}});
    }
    SECTION("suppressed prompts and plain confirmations carry the filtered saved values") {
        Values saved = full;
        saved["PURGE"] = "1";
        check_run(both, with_saved(panel, false, saved), Action::Run, full);
        check_run(temp, with_saved(panel_click(false, true), false, extra), Action::ConfirmRun,
                  partial);
        check_run(no_params(), with_saved(panel, false, partial), Action::Run);
    }
}

TEST_CASE("unknown parameters accept only saved values", "[macro][run_decision]") {
    const auto unknown = unknown_params();
    const auto computed = router_click(false, {{"TEMP", "250"}});
    const Values saved{{"PURGE", "1"}};
    const Values unfiltered{{"PURGE", "1"}, {"TEMP", "210"}};
    check_run(unknown, computed, Action::PromptUnknown);
    check_run(unknown, with_saved(computed, true, saved), Action::PromptUnknown, saved);
    check_run(unknown, with_saved(computed, false, saved), Action::Run, saved);
    check_run(unknown, with_saved(panel_click(false, false), false, unfiltered), Action::Run,
              unfiltered);
    check_run(unknown, with_saved(widget_click(false, false, false), true, saved), Action::Run,
              saved);
}

TEST_CASE("saved defaults are offered for declared and free-form parameters only",
          "[macro][run_decision]") {
    CHECK(helix::macro_takes_saved_defaults(MacroParamKnowledge::KNOWN_PARAMS));
    CHECK(helix::macro_takes_saved_defaults(MacroParamKnowledge::UNKNOWN));
    CHECK_FALSE(helix::macro_takes_saved_defaults(MacroParamKnowledge::KNOWN_NO_PARAMS));
}

TEST_CASE("a held job confirms execution once before a macro runs or prompts",
          "[macro][run_decision][held_job]") {
    const bool safety = GENERATE(false, true);
    CAPTURE(safety);
    auto held = panel_click(false, safety);
    held.job_holds_machine = true;
    for (const auto& info : {no_params(), params({"TEMP"}), unknown_params()}) {
        check_run(info, held, Action::ConfirmHeldJob);
    }
    SECTION("accepting the held-job dialog still collects parameters") {
        held.held_job_confirmed = true;
        check_run(no_params(), held, Action::Run);
        check_run(params({"TEMP"}), held, Action::Prompt);
        check_run(unknown_params(), held, Action::PromptUnknown);
    }
    SECTION("the dangerous dialog takes precedence and is sufficient") {
        held.dangerous = true;
        check_run(no_params(), held, Action::ConfirmDangerous);
        held.dangerous_confirmed = true;
        check_run(no_params(), held, Action::Run);
    }
    SECTION("print controls follow the configured plain-run policy") {
        held.print_control = true;
        check_run(no_params(), held, safety ? Action::ConfirmRun : Action::Run);
    }
}
