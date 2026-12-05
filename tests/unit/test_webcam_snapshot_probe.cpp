// Copyright (C) 2025-2026 356C LLC
// SPDX-License-Identifier: GPL-3.0-or-later

// A real HTTP server exercises libhv's distinct connection and response deadlines.
// A go2rtc snapshot may wait for a keyframe while its host is already reachable.

#include "../../include/moonraker_discovery_sequence.h"
#include "../test_helpers/loopback_http_server.h"
#include "system/platform_tls.h"

#include <chrono>
#include <string>
#include <thread>

#include "../catch_amalgamated.hpp"

using namespace helix;

namespace {

// Above the connect timeout and below the response timeout (#1205).
constexpr int kSlowResponseMs = 2500;

const std::string kJpegBody = "\xFF\xD8\xFF\xE0 fake jpeg payload \xFF\xD9";

/// The probe fixtures, served for the life of the object.
class ProbeServer : public test::LoopbackHttpServer {
  public:
    ProbeServer() {
        service().GET("/fast.jpg", [](HttpRequest*, HttpResponse* resp) {
            resp->content_type = APPLICATION_OCTET_STREAM;
            resp->body = kJpegBody;
            return 200;
        });
        service().GET("/slow.jpg", [](HttpRequest*, HttpResponse* resp) {
            std::this_thread::sleep_for(std::chrono::milliseconds(kSlowResponseMs));
            resp->content_type = APPLICATION_OCTET_STREAM;
            resp->body = kJpegBody;
            return 200;
        });
        service().GET("/missing.jpg", [](HttpRequest*, HttpResponse* resp) {
            resp->body = "no such camera";
            return 404;
        });
        service().GET("/live", [](HttpRequest*, HttpResponse* resp) {
            resp->SetHeader("Content-Type", "multipart/x-mixed-replace; boundary=frame");
            resp->body = "--frame\r\nContent-Type: image/jpeg\r\n\r\n" + kJpegBody + "\r\n";
            return 200;
        });
        service().GET("/login", [](HttpRequest*, HttpResponse* resp) {
            resp->SetHeader("Content-Type", "text/html");
            resp->body = "<html>Sign in</html>";
            return 200;
        });
        start();
    }
};

/// Run fn and report how long it took, in milliseconds.
template <typename Fn> long long time_ms(Fn&& fn) {
    const auto start = std::chrono::steady_clock::now();
    fn();
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                 start)
        .count();
}

} // namespace

TEST_CASE("A failed snapshot does not discard an independently working MJPEG stream",
          "[webcam][discovery][probe]") {
    ProbeServer server;
    REQUIRE(server.started());
    WebcamInfo cam;
    cam.service = "mjpegstreamer";
    cam.snapshot_url = server.url("/missing.jpg");
    cam.stream_url = server.url("/live");

    SECTION("working stream remains selectable for video only") {
        probe_configured_webcam(cam);
        CHECK(cam.unavailable_reason.empty());
        CHECK(cam.snapshot_url.empty());
        CHECK(webcam::auto_pick({cam}).has_value());
        CHECK_FALSE(webcam::photo_pick({cam}).has_value());
    }
    SECTION("HTTP success for a login page does not identify a camera") {
        cam.stream_url = server.url("/login");
        probe_configured_webcam(cam);
        CHECK_FALSE(webcam::auto_pick({cam}).has_value());
    }
    SECTION("snapshot-only services keep their existing fallback") {
        cam.service = "webrtc-go2rtc";
        probe_configured_webcam(cam);
        CHECK_FALSE(webcam::auto_pick({cam}).has_value());
    }
}

TEST_CASE("Snapshot probe accepts an endpoint slower than the connect budget",
          "[webcam][discovery][probe][1205][slow]") {
    ProbeServer server;
    REQUIRE(server.started());

    // The regression for #1205: a live go2rtc camera that needs ~2.5s to produce
    // its first keyframe must be kept, not discarded as unreachable.
    REQUIRE(probe_snapshot_reachable(server.url("/slow.jpg")));
}

TEST_CASE("Snapshot probe distinguishes an available snapshot from a missing one",
          "[webcam][discovery][probe][1205]") {
    ProbeServer server;
    REQUIRE(server.started());
    CHECK(probe_snapshot_reachable(server.url("/fast.jpg")));
    CHECK_FALSE(probe_snapshot_reachable(server.url("/missing.jpg")));
}

TEST_CASE("Snapshot probe rejects a dead address without waiting out the response budget",
          "[webcam][discovery][probe][1205]") {
    const std::string dead =
        "http://127.0.0.1:" + std::to_string(test::free_loopback_port()) + "/frame.jpeg";

    bool reachable = true;
    const long long elapsed_ms = time_ms([&] { reachable = probe_snapshot_reachable(dead); });

    REQUIRE_FALSE(reachable);
    REQUIRE(elapsed_ms < kSnapshotProbeTotalTimeoutSec * 1000);
    REQUIRE(kSnapshotProbeTotalTimeoutSec > kSnapshotProbeConnectTimeoutSec);
}

TEST_CASE("https goes to the platform TLS stack only when libhv has none",
          "[webcam][discovery][probe][1891]") {
    // libhv is built without SSL on Android: an https probe through it fails
    // without reaching the camera, so it has to take the platform bridge.
    REQUIRE(needs_platform_tls("https://cam.example/snapshot", false));
    REQUIRE(needs_platform_tls("HTTPS://cam.example/snapshot", false));

    // Plain http works through libhv everywhere and keeps its two budgets.
    REQUIRE_FALSE(needs_platform_tls("http://192.168.1.5/snapshot", false));
    REQUIRE_FALSE(needs_platform_tls("http://httpsproxy.local/snapshot", false));

    // With SSL compiled in, libhv handles https itself.
    REQUIRE_FALSE(needs_platform_tls("https://cam.example/snapshot", true));
}
