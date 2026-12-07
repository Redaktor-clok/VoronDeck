// Copyright (C) 2025-2026 356C LLC
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app_globals.h"
#include "i_moonraker_api.h"
#include "moonraker_client.h"
#include "moonraker_discovery_sequence.h"
#include "printer_state.h"

namespace helix {

void MoonrakerDiscoverySequence::read_printer_info(uint64_t seq, SharedCallback<void()> next,
                                                   bool retry_on_timeout) {
    if (is_stale() || !is_current_sequence(seq))
        return;

    client_.send_jsonrpc(
        "printer.info", {},
        [this, seq, next](const json& response) {
            if (is_stale() || !is_current_sequence(seq))
                return;
            if (const auto it = response.find("result"); it != response.end()) {
                apply_printer_info(*it);
            }
            next();
        },
        [this, seq, next, retry_on_timeout](const MoonrakerError& error) {
            if (is_stale() || !is_current_sequence(seq) ||
                error.type == MoonrakerErrorType::CONNECTION_LOST)
                return;
            if (error.type == MoonrakerErrorType::TIMEOUT) {
                if (retry_on_timeout) {
                    spdlog::warn("[Discovery] printer.info timed out, retrying once");
                    read_printer_info(seq, next, false);
                } else {
                    // The readiness gate and objects list already succeeded. Live webhooks
                    // will supply Klippy's state after the regular subscription is installed.
                    spdlog::warn(
                        "[Discovery] printer.info timed out again, continuing to subscribe");
                    next();
                }
                return;
            }
            if (!stop_for_refused_login(error)) {
                client_.emit_event(MoonrakerEventType::DISCOVERY_FAILED, error.message, true);
                if (on_error_discovery_) {
                    auto cb = std::move(on_error_discovery_);
                    on_complete_discovery_ = nullptr;
                    cb(error.message);
                }
            }
        },
        0, /*silent=*/true);
}

void MoonrakerDiscoverySequence::apply_printer_info(const json& result) {
    auto hostname = result.value("hostname", "unknown");
    std::string software_version;
    bool kalico = false;
    {
        std::lock_guard<std::mutex> lock(hardware_mutex_);
        reported_hostname_ = hostname;
        publish_identity_locked();
        hardware_.apply_printer_info(result);
        software_version = hardware_.software_version();
        kalico = hardware_.is_kalico();
    }
    const KlippyStatus status = parse_klippy_status(result);
    const std::string& state = status.state;
    const std::string& state_message = status.state_message;

    if (kalico) {
        spdlog::info("[Moonraker Client] Kalico firmware detected");
    }

    spdlog::debug("[Moonraker Client] Printer hostname: {}", hostname);
    spdlog::debug("[Moonraker Client] Klipper software version: {}", software_version);
    if (!state_message.empty()) {
        spdlog::info("[Moonraker Client] Printer state: {}", state_message);
    }

    // Live status can change while printer.info is in flight. Only seed an unset state.
    const std::optional<KlippyState> seed =
        state == "disconnected" ? std::optional(KlippyState::SHUTDOWN) : parse_klippy_state(state);
    if (seed == KlippyState::SHUTDOWN || seed == KlippyState::ERROR) {
        spdlog::warn("[Moonraker Client] Printer is in {} state at startup", state);
    } else if (seed == KlippyState::STARTUP) {
        spdlog::info("[Moonraker Client] Printer is starting up");
    }
    if (seed) {
        get_printer_state().set_klippy_state_if_unseeded(*seed, state_message);
    }
}

} // namespace helix
