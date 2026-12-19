/*
 * jdwp_stub_windows.cpp — the JDWP service surface, inert on Windows.
 *
 * daemon/jdwp_service.cpp speaks the JDWP handshake through /proc and the
 * per-app debug sockets of an Android device; none of that model exists on a
 * Windows host. services.cpp and main.cpp still reference the entry points
 * unconditionally, so provide them as harmless no-ops: init_jdwp() succeeds,
 * the service creators return "no socket", and a "jdwp:<pid>" request gets an
 * empty fd (which adbd reports as an unknown service).
 */

#include "sysdeps.h"

#include "daemon/jdwp_service.h"

#include <android-base/logging.h>

int init_jdwp() {
    return 0;
}

asocket* create_jdwp_service_socket() {
    return nullptr;
}

asocket* create_jdwp_tracker_service_socket() {
    return nullptr;
}

asocket* create_app_tracker_service_socket() {
    return nullptr;
}

unique_fd create_jdwp_connection_fd(pid_t jdwp_pid) {
    (void)jdwp_pid;
    return unique_fd{};
}
