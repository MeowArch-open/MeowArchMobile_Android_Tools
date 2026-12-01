// MeowArchMobile adb standalone build — mDNS API stubs.
//
// Upstream gets mDNS from two backends: openscreen (fetched from
// chromium.googlesource.com, not an AOSP component) and mDNSResponder
// (external/mdnsresponder, a client stub that needs the mdnsd *daemon* running
// and talking over a Unix socket). Neither is buildable in a standalone host
// package, so transport_mdns.cpp and mdnsresponder_client.cpp are not compiled
// and this file provides the same internal API (see client/transport_mdns.h).
//
// Behaviour: mDNS discovery is off. `adb mdns check` / `adb mdns services`
// say so, `adb server-status` reports the backend as MDNS_DISABLED, and
// `adb pair`/`adb connect` with a bare service name report it could not be
// resolved — what upstream does with ADB_MDNS=0. Nothing pretends to have
// found a device.
#include <optional>
#include <string>

#include "adb_mdns.h"
#include "client/mdns_utils.h"
#include "client/transport_mdns.h"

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

void OnServiceReceiverResult(const ServiceInfo&, ServiceInfoState) {}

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
