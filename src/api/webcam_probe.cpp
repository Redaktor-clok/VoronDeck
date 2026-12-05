// Copyright (C) 2025-2026 356C LLC
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app_globals.h"
#include "helix_version.h"
#include "hv/hssl.h"
#include "hv/requests.h"
#include "i_moonraker_api.h"
#include "moonraker_discovery_sequence.h"
#include "system/platform_tls.h"
#include "text_io.h"

#include <spdlog/spdlog.h>

#ifdef __ANDROID__
#include "system/http_android.h"
#endif

namespace helix {

bool probe_snapshot_reachable(const std::string& snapshot_url) {
#ifdef __ANDROID__
    if (needs_platform_tls(snapshot_url, HV_WITH_SSL)) {
        // This runs on the WebSocket thread, so the bridge gets the probe's total
        // budget as one deadline over connect, handshake and response. The
        // platform bridge has no separate connect budget, and accepts any 2xx.
        std::string body;
        const bool ok =
            android::https_get_bytes(snapshot_url, HELIX_USER_AGENT, kSnapshotProbeTotalTimeoutSec,
                                     kMaxPlatformSnapshotBytes, body);
        if (!ok) {
            spdlog::debug("[Discovery] Snapshot probe of {} via platform TLS failed", snapshot_url);
        }
        return ok;
    }
#endif
    auto req = std::make_shared<HttpRequest>();
    req->method = HTTP_GET;
    req->url = snapshot_url;
    req->connect_timeout = kSnapshotProbeConnectTimeoutSec;
    req->timeout = kSnapshotProbeTotalTimeoutSec;
    auto resp = requests::request(req);
    if (resp && resp->status_code == 200) {
        return true;
    }
    // Distinguish the two failure shapes in the log: a status code means something
    // answered and said no; "no response" means connect or the response budget ran
    // out. The second is the one worth re-reading if a working camera is dropped.
    if (resp) {
        spdlog::debug("[Discovery] Snapshot probe of {} answered {}", snapshot_url,
                      static_cast<int>(resp->status_code));
    } else {
        spdlog::debug("[Discovery] Snapshot probe of {} got no response within {}s "
                      "(connect budget {}s)",
                      snapshot_url, kSnapshotProbeTotalTimeoutSec, kSnapshotProbeConnectTimeoutSec);
    }
    return false;
}

// Check the response headers without collecting the open-ended MJPEG body.
static bool probe_mjpeg_stream(const WebcamInfo& cam) {
    if (!webcam::is_mjpeg_service(cam.service) || cam.stream_url.empty())
        return false;
    std::string url = cam.stream_url;
    if (url.front() == '/') {
        if (auto* api = get_moonraker_api())
            api->resolve_webcam_url(url);
    }
    if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0)
        return false;

    auto req = std::make_shared<HttpRequest>();
    req->method = HTTP_GET;
    req->url = url;
    req->connect_timeout = kSnapshotProbeConnectTimeoutSec;
    req->timeout = kSnapshotProbeConnectTimeoutSec;
    bool reachable = false;
    req->http_cb = [&](HttpMessage* msg, http_parser_state state, const char*, size_t) {
        if (state != HP_HEADERS_COMPLETE)
            return;
        const auto* response = static_cast<HttpResponse*>(msg);
        const std::string type = msg->GetHeader("Content-Type");
        const auto mime = text_io::trim(std::string_view(type).substr(0, type.find(';')));
        reachable = response->status_code == 200 &&
                    (text_io::equals_ignore_case(mime, "multipart/x-mixed-replace") ||
                     text_io::equals_ignore_case(mime, "image/jpeg"));
        req->Cancel();
    };
    requests::request(req);
    return reachable;
}

void probe_configured_webcam(WebcamInfo& cam) {
    const auto& snapshot = cam.snapshot_url;
    if (snapshot.rfind("http://", 0) != 0 && snapshot.rfind("https://", 0) != 0)
        return;
    if (probe_snapshot_reachable(snapshot))
        return;
    if (probe_mjpeg_stream(cam)) {
        spdlog::debug("[Discovery] Webcam '{}' is streaming without a snapshot", cam.name);
        cam.snapshot_url.clear();
        return;
    }
    spdlog::warn("[Discovery] Configured webcam '{}' unreachable at {}",
                 cam.name.empty() ? "<unnamed>" : cam.name, snapshot);
    cam.unavailable_reason = "unreachable at " + snapshot;
}

} // namespace helix
