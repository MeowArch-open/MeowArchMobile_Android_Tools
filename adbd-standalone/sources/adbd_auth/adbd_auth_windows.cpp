/*
 * adbd_auth_windows.cpp — the libadbd_auth surface, for the Windows build.
 *
 * On Android, adbd talks to the framework over an abstract unix socket named
 * "adbd": the framework forwards "authorized" / "disconnected" notifications
 * and adbd asks it to show the "Allow USB debugging?" dialog. A Windows host
 * has neither that socket nor a framework. The counterpart on this side is
 * deliberately inert — an empty key store — so that every client has to come
 * in through ADBD_NO_AUTH=1 (patch 0002), or through a host key that has
 * already been authorized in a previous run (the key file is trusted as-is;
 * see daemon/auth.cpp).
 *
 * The one function that must not be a trivial no-op is adbd_auth_run():
 * daemon/main.cpp starts it on a detached thread and LOG(FATAL)s if it ever
 * returns. Here it blocks on the context's own condition variable forever, so
 * the thread costs nothing and dies with the process.
 *
 * The context is opaque, so any layout works, but it is kept to one word so a
 * future real implementation has an obvious place to grow.
 */

#include "include/adbd_auth.h"

#include <android-base/logging.h>

#include <chrono>
#include <condition_variable>
#include <mutex>

namespace {

struct WinAuthContext {
    std::mutex mutex;
    std::condition_variable cv;
    bool stop = false;
};

WinAuthContext* ToCtx(AdbdAuthContext* ctx) {
    return reinterpret_cast<WinAuthContext*>(ctx);
}

}  // namespace

extern "C" {

AdbdAuthContext* adbd_auth_new(AdbdAuthCallbacks* callbacks) {
    if (callbacks == nullptr || callbacks->version != 1) {
        LOG(ERROR) << "adbd_auth: unusable AdbdAuthCallbacks (version "
                   << (callbacks == nullptr ? 0u : callbacks->version) << ")";
        return nullptr;
    }
    return reinterpret_cast<AdbdAuthContext*>(new WinAuthContext());
}

void adbd_auth_delete(AdbdAuthContext* ctx) {
    if (ctx == nullptr) return;
    WinAuthContext* c = ToCtx(ctx);
    {
        std::lock_guard<std::mutex> lock(c->mutex);
        c->stop = true;
    }
    c->cv.notify_all();
    delete c;
}

void adbd_auth_run(AdbdAuthContext* ctx) {
    WinAuthContext* c = ToCtx(ctx);
    if (c == nullptr) return;
    LOG(INFO) << "adbd_auth: Windows build has no framework auth service; "
                 "authorized keys come from ADBD_NO_AUTH or the adbkey file";
    std::unique_lock<std::mutex> lock(c->mutex);
    while (!c->stop) {
        c->cv.wait_for(lock, std::chrono::hours(1));
    }
}

void adbd_auth_get_public_keys(AdbdAuthContext*,
                               bool (*)(void* opaque, const char* public_key, size_t len),
                               void*) {
    // No keystore on Windows: nothing to enumerate.
}

uint64_t adbd_auth_notify_auth(AdbdAuthContext*, const char*, size_t) {
    // Nothing to tell. The id is only used for adbd_auth_notify_disconnect.
    return 0;
}

void adbd_auth_notify_disconnect(AdbdAuthContext*, uint64_t) {}

void adbd_auth_prompt_user(AdbdAuthContext*, const char*, size_t, void*) {
    LOG(WARNING) << "adbd_auth: cannot prompt a user for authorization on Windows; "
                    "set ADBD_NO_AUTH=1 or pre-authorize the client key";
}

uint64_t adbd_auth_prompt_user_with_id(AdbdAuthContext*, const char*, size_t, void*) {
    LOG(WARNING) << "adbd_auth: cannot prompt a user for authorization on Windows; "
                    "set ADBD_NO_AUTH=1 or pre-authorize the client key";
    return 0;
}

uint64_t adbd_auth_tls_device_connected(AdbdAuthContext*, AdbTransportType, const char*, size_t) {
    return 0;
}

void adbd_auth_tls_device_disconnected(AdbdAuthContext*, AdbTransportType, uint64_t) {}

uint32_t adbd_auth_get_max_version() {
    return 1;
}

bool adbd_auth_supports_feature(AdbdAuthFeature) {
    return false;
}

void adbd_auth_send_tls_server_port(AdbdAuthContext*, uint16_t) {}

}  // extern "C"
