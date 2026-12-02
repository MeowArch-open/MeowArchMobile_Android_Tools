// MeowArchMobile adb standalone build — mDNS API, with no discovery backend.
//
// Upstream gets mDNS from two backends: openscreen (fetched from
// chromium.googlesource.com, not an AOSP component) and adbmdns (a Rust
// zero-config stack under client/adbmdns, built with cargo + cbindgen).
// Neither is buildable in a standalone host package, so client/transport_mdns.cpp
// and its backends are not compiled and this file provides the same internal
// API (see client/transport_mdns.h and adb_mdns.h).
//
// What is real since the 26Q2 tree: client/discovered_services.cpp is compiled,
// so the discovered-service table, `mdns track-services` (client/mdns_tracker.cpp)
// and the types all of that uses (ServiceInfo, ServiceInfoState, IPv4Address,
// IPv6Address) come from upstream's own headers, unchanged. Only the backend
// that would fill the table, and the env-var switch that turns it on, are here.
//
// Behaviour: mDNS discovery is off. `adb mdns check` / `adb mdns services`
// say so, `adb server-status` reports the backend as MDNS_DISABLED, and
// `adb pair`/`adb connect` with a bare service name report it could not be
// resolved — what upstream does with ADB_MDNS=0. Nothing pretends to have
// found a device.
#include <optional>
#include <string>

#include "adb_mdns.h"
#include "client/mdns_tracker.h"
#include "client/mdns_utils.h"
#include "client/transport_mdns.h"
#include "socket.h"

namespace mdns {

// Upstream's test is `!getenv("ADB_MDNS") || strcmp(..., "0")`. There is no
// backend here, so the answer is always no; the variable cannot turn it on.
bool is_enabled() {
    return false;
}

// Only asked once is_enabled() is true upstream; kept for link completeness.
bool should_use_openscreen() {
    return false;
}

}  // namespace mdns

#ifdef _WIN32
asocket* create_mdns_tracker() {
    return nullptr;
}
#endif

// Upstream's entry point picks between the backends; there are none to pick.
void init_mdns_transport_discovery() {}

void mdns_cleanup() {}

std::string mdns_check() {
    return "mdns daemon version [unavailable: this build has no mDNS backend]";
}

std::string mdns_list_discovered_services() {
    return "no mDNS services (this build has no mDNS backend)";
}

std::optional<ServiceInfo> mdns_get_connect_service_info(const std::string&) {
    return std::nullopt;
}

std::optional<ServiceInfo> mdns_get_pairing_service_info(const std::string&) {
    return std::nullopt;
}

bool adb_secure_connect_by_service_name(const std::string&) {
    return false;
}

// client/mdns_tracker.cpp is Linux-only here (it pulls the protobuf text
// formatter and adb_wifi's device_tracker_enqueue, which the Windows build
// leaves out), but services.cpp calls create_mdns_tracker() to serve
// `mdns track-services`. With no backend the table is always empty, so the
// Windows build answers with a closed socket instead of an empty stream.
