/*
 * shell_service_windows.cpp — StartSubprocess()/StartCommandInProcess() for a
 * mingw-w64 build of adbd.
 *
 * Upstream daemon/shell_service.cpp is built around fork(), pty(7) and Unix
 * pipes, none of which exist on Windows:
 *
 *   * there is no fork, so the child is a CreateProcessW() of cmd.exe;
 *   * there is no PTY, so "interactive" shells are raw pipes too (no echo, no
 *     line editing — this is the same trade-off `adb shell` on a Windows
 *     device would make, and cmd.exe still works fine non-interactively);
 *   * adb_poll() on Windows only understands adb sockets (WSAPoll cannot watch
 *     pipes at all — it fills POLLNVAL for them), so every parent-side
 *     endpoint has to be one half of an adb_socketpair().
 *
 * The structure otherwise follows upstream: for the shell protocol a third
 * socketpair intercepts the data so stdout/stderr can be tagged separately and
 * the exit code appended as a packet on the same stream; without the protocol
 * the socketpair is handed straight to the local-socket machinery.
 *
 * Child-side plumbing: adb_get_os_handle() gives the underlying SOCKET for an
 * adb fd, which is also a valid Win32 HANDLE we can mark inheritable and put in
 * STARTUPINFO's hStd* fields. sysdeps_win32.cpp's _fh_socket_get_os_handle()
 * returns exactly that.
 */

#define TRACE_TAG SHELL

#include "sysdeps.h"

#include "daemon/shell_service.h"

#include <errno.h>
#include <stdio.h>

#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <android-base/logging.h>
#include <android-base/stringprintf.h>
#include <private/android_logger.h>

#include "adb.h"
#include "adb_io.h"
#include "adb_trace.h"
#include "adb_unique_fd.h"
#include "adb_utils.h"
#include "daemon/logging.h"
#include "security_log_tags.h"
#include "shell_protocol.h"

namespace {

bool CreateSocketpair(unique_fd* fd1, unique_fd* fd2) {
    int sockets[2];
    if (adb_socketpair(sockets) < 0) {
        PLOG(ERROR) << "cannot create socket pair";
        return false;
    }
    fd1->reset(sockets[0]);
    fd2->reset(sockets[1]);
    return true;
}

std::wstring Utf8ToWide(const std::string& s) {
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

// cmd.exe is the closest thing Windows has to /system/bin/sh. A bare
// `adb shell` gets an interactive cmd; a command gets `cmd /d /c <line>`,
// keeping the client's quoting exactly as it sent it (adb shell hands the
// arguments over as one string already, same as with sh -c).
std::string ShellExecutable() {
    char buf[MAX_PATH];
    if (GetEnvironmentVariableA("COMSPEC", buf, sizeof(buf)) > 0) {
        return std::string(buf);
    }
    return "cmd.exe";
}

HANDLE OsHandle(borrowed_fd fd) {
    return reinterpret_cast<HANDLE>(adb_get_os_handle(fd));
}

class Subprocess {
  public:
    Subprocess(std::string command, SubprocessProtocol protocol)
        : command_(std::move(command)), protocol_(protocol) {}

    ~Subprocess() { WaitForExit(); }

    int ReleaseLocalSocket() { return local_socket_sfd_.release(); }

    DWORD pid() const { return pid_; }

    bool Start(std::string* error);

    static void StartThread(std::unique_ptr<Subprocess> subprocess);

  private:
    bool ConnectProtocolEndpoints(std::string* error);

    static void ThreadHandler(void* userdata);
    void PassDataStreams();
    void WaitForExit();

    unique_fd* PollLoop(adb_pollfd* pfds);
    unique_fd* PassInput();
    unique_fd* PassOutput(unique_fd* sfd, ShellProtocol::Id id);

    const std::string command_;
    SubprocessProtocol protocol_;
    bool started_ = false;
    HANDLE process_ = nullptr;
    DWORD pid_ = 0;
    unique_fd local_socket_sfd_;

    unique_fd stdinout_sfd_, stderr_sfd_, protocol_sfd_;
    std::unique_ptr<ShellProtocol> input_, output_;
    size_t input_bytes_left_ = 0;
};

bool Subprocess::Start(std::string* error) {
    if (command_.empty()) {
        __android_log_security_bswrite(SEC_TAG_ADB_SHELL_INTERACTIVE, "");
    } else {
        __android_log_security_bswrite(SEC_TAG_ADB_SHELL_CMD, command_.c_str());
    }

    unique_fd child_stdinout_sfd, child_stderr_sfd;

    if (!CreateSocketpair(&stdinout_sfd_, &child_stdinout_sfd)) {
        *error = android::base::StringPrintf("failed to create socketpair for stdin/out: %s",
                                             strerror(errno));
        return false;
    }
    // Raw subprocess + shell protocol allows for splitting stderr.
    if (protocol_ == SubprocessProtocol::kShell &&
        !CreateSocketpair(&stderr_sfd_, &child_stderr_sfd)) {
        *error = android::base::StringPrintf("failed to create socketpair for stderr: %s",
                                             strerror(errno));
        return false;
    }

    std::string exe = ShellExecutable();
    std::wstring wexe = Utf8ToWide(exe);

    // Build a properly quoted command line. Arguments that need it are quoted
    // and internal quotes are backslash-escaped, per the rules CreateProcessW's
    // CRT parser (and cmd.exe) use.
    auto quote = [](const std::wstring& arg) {
        if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos) {
            return arg;
        }
        std::wstring out = L"\"";
        size_t backslashes = 0;
        for (wchar_t c : arg) {
            if (c == L'\\') {
                ++backslashes;
                continue;
            }
            if (c == L'"') {
                out.append(backslashes * 2 + 1, L'\\');
                out.push_back(L'"');
            } else {
                out.append(backslashes, L'\\');
                out.push_back(c);
            }
            backslashes = 0;
        }
        out.append(backslashes * 2, L'\\');
        out.push_back(L'"');
        return out;
    };

    std::wstring wcmd = L"\"" + wexe + L"\"";
    if (!command_.empty()) {
        wcmd += L" /d /s /c \"";
        wcmd += Utf8ToWide(command_);
        wcmd += L"\"";
    }

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    // The child reads stdin from the socketpair and writes stdout/stderr back
    // through it. The SOCKET handle doubles as a Win32 handle.
    si.hStdInput = OsHandle(child_stdinout_sfd);
    si.hStdOutput = si.hStdInput;
    si.hStdError = child_stderr_sfd != -1 ? OsHandle(child_stderr_sfd) : si.hStdInput;

    SetHandleInformation(si.hStdInput, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    if (si.hStdError != si.hStdInput) {
        SetHandleInformation(si.hStdError, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    }

    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(wexe.c_str(), wcmd.data(), nullptr, nullptr,
                        /*bInheritHandles=*/TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si,
                        &pi)) {
        *error = android::base::StringPrintf("CreateProcessW(%s) failed: %s", exe.c_str(),
                                             android::base::SystemErrorCodeToString(
                                                     GetLastError())
                                                     .c_str());
        return false;
    }

    SetHandleInformation(si.hStdInput, HANDLE_FLAG_INHERIT, 0);
    if (si.hStdError != si.hStdInput) {
        SetHandleInformation(si.hStdError, HANDLE_FLAG_INHERIT, 0);
    }

    CloseHandle(pi.hThread);
    process_ = pi.hProcess;
    pid_ = pi.dwProcessId;
    started_ = true;

    // Parent no longer needs the child's ends.
    child_stdinout_sfd.reset(-1);
    child_stderr_sfd.reset(-1);

    if (!ConnectProtocolEndpoints(error)) {
        TerminateProcess(process_, 1);
        return false;
    }
    return true;
}

bool Subprocess::ConnectProtocolEndpoints(std::string* error) {
    if (protocol_ == SubprocessProtocol::kNone) {
        // No protocol: all streams pass through the stdinout FD and hook
        // directly into the local socket for raw data transfer.
        local_socket_sfd_.reset(stdinout_sfd_.release());
    } else {
        // Required for shell protocol: create another socketpair to intercept data.
        if (!CreateSocketpair(&protocol_sfd_, &local_socket_sfd_)) {
            *error = android::base::StringPrintf(
                    "failed to create socketpair to intercept data: %s", strerror(errno));
            return false;
        }
        input_ = std::make_unique<ShellProtocol>(protocol_sfd_);
        output_ = std::make_unique<ShellProtocol>(protocol_sfd_);
        if (!input_ || !output_) {
            *error = "failed to allocate shell protocol objects";
            return false;
        }

        // Don't let reads/writes to the subprocess block our thread.
        for (int fd : {stdinout_sfd_.get(), stderr_sfd_.get()}) {
            if (fd >= 0) {
                if (!set_file_block_mode(fd, false)) {
                    *error = android::base::StringPrintf(
                            "failed to set non-blocking mode for fd %d", fd);
                    return false;
                }
            }
        }
    }

    return true;
}

void Subprocess::StartThread(std::unique_ptr<Subprocess> subprocess) {
    Subprocess* raw = subprocess.release();
    std::thread(ThreadHandler, raw).detach();
}

void Subprocess::ThreadHandler(void* userdata) {
    Subprocess* subprocess = reinterpret_cast<Subprocess*>(userdata);
    adb_thread_setname(android::base::StringPrintf("shell svc %lu", subprocess->pid()));
    subprocess->PassDataStreams();
    delete subprocess;
}

void Subprocess::PassDataStreams() {
    if (protocol_sfd_ == -1) {
        return;
    }

    adb_pollfd pfds[3];
    pfds[0] = {.fd = stdinout_sfd_.get(), .events = POLLIN};
    pfds[1] = {.fd = stderr_sfd_.get(), .events = POLLIN};
    pfds[2] = {.fd = protocol_sfd_.get(), .events = POLLIN};

    while (protocol_sfd_ != -1 && (stdinout_sfd_ != -1 || stderr_sfd_ != -1)) {
        unique_fd* dead_sfd = PollLoop(pfds);
        if (dead_sfd) {
            for (auto& pfd : pfds) {
                if (pfd.fd == dead_sfd->get()) {
                    pfd.fd = -1;
                    pfd.events = 0;
                }
            }
            if (dead_sfd == &protocol_sfd_) {
                // The client is gone; terminate the child (the Windows
                // equivalent of the SIGHUP upstream sends).
                if (process_) {
                    TerminateProcess(process_, 1);
                }
                stdinout_sfd_.reset();
                stderr_sfd_.reset();
            }
            dead_sfd->reset();
        }
    }
}

unique_fd* Subprocess::PollLoop(adb_pollfd* pfds) {
    unique_fd* dead_sfd = nullptr;
    adb_pollfd& stdinout_pfd = pfds[0];
    adb_pollfd& stderr_pfd = pfds[1];
    adb_pollfd& protocol_pfd = pfds[2];

    while (!dead_sfd) {
        if (adb_poll(pfds, 3, -1) < 0) {
            if (errno == EINTR) {
                continue;
            }
            PLOG(ERROR) << "poll failed, closing subprocess pipes";
            stdinout_sfd_.reset(-1);
            stderr_sfd_.reset(-1);
            return nullptr;
        }

        if (stdinout_pfd.fd != -1 && (stdinout_pfd.revents & POLLIN)) {
            dead_sfd = PassOutput(&stdinout_sfd_, ShellProtocol::kIdStdout);
        }
        if (!dead_sfd && stderr_pfd.fd != -1 && (stderr_pfd.revents & POLLIN)) {
            dead_sfd = PassOutput(&stderr_sfd_, ShellProtocol::kIdStderr);
        }
        if (!dead_sfd && protocol_pfd.fd != -1 && (protocol_pfd.revents & POLLIN)) {
            dead_sfd = PassInput();
            if (input_bytes_left_) {
                protocol_pfd.events &= ~POLLIN;
                stdinout_pfd.events |= POLLOUT;
            }
        }
        if (!dead_sfd && stdinout_pfd.fd != -1 && (stdinout_pfd.revents & POLLOUT)) {
            dead_sfd = PassInput();
            if (!input_bytes_left_) {
                protocol_pfd.events |= POLLIN;
                stdinout_pfd.events &= ~POLLOUT;
            }
        }

        auto poll_finished = [](int events) {
            return (events & POLLIN) == 0 &&
                   (events & (POLLHUP | POLLERR | POLLNVAL)) != 0;
        };
        if (poll_finished(stdinout_pfd.revents)) return &stdinout_sfd_;
        if (poll_finished(stderr_pfd.revents)) return &stderr_sfd_;
        if (poll_finished(protocol_pfd.revents)) return &protocol_sfd_;
    }
    return dead_sfd;
}

unique_fd* Subprocess::PassInput() {
    if (!input_bytes_left_) {
        if (!input_->Read()) {
            if (errno != 0) {
                PLOG(ERROR) << "error reading protocol FD " << protocol_sfd_.get();
            }
            return &protocol_sfd_;
        }

        if (stdinout_sfd_ != -1) {
            switch (input_->id()) {
                case ShellProtocol::kIdWindowSizeChange:
                    // No PTY, so there is no window to resize. Ignore it.
                    break;
                case ShellProtocol::kIdStdin:
                    input_bytes_left_ = input_->data_length();
                    break;
                case ShellProtocol::kIdCloseStdin:
                    if (adb_shutdown(stdinout_sfd_, SHUT_WR) == 0) {
                        return nullptr;
                    }
                    PLOG(ERROR) << "failed to shutdown writes to FD " << stdinout_sfd_.get();
                    return &stdinout_sfd_;
                default:
                    break;
            }
        }
    }

    if (input_bytes_left_ > 0) {
        int index = input_->data_length() - input_bytes_left_;
        int bytes = adb_write(stdinout_sfd_, input_->data() + index, input_bytes_left_);
        if (bytes == 0 || (bytes < 0 && errno != EAGAIN)) {
            if (bytes < 0) {
                PLOG(ERROR) << "error reading stdin FD " << stdinout_sfd_.get();
            }
            input_bytes_left_ = 0;
            return &stdinout_sfd_;
        } else if (bytes > 0) {
            input_bytes_left_ -= bytes;
        }
    }

    return nullptr;
}

unique_fd* Subprocess::PassOutput(unique_fd* sfd, ShellProtocol::Id id) {
    int bytes = adb_read(*sfd, output_->data(), output_->data_capacity());
    if (bytes == 0 || (bytes < 0 && errno != EAGAIN)) {
        if (bytes < 0) {
            PLOG(ERROR) << "error reading output FD " << sfd->get();
        }
        return sfd;
    }

    if (bytes > 0 && !output_->Write(id, bytes)) {
        if (errno != 0) {
            PLOG(ERROR) << "error reading protocol FD " << protocol_sfd_.get();
        }
        return &protocol_sfd_;
    }

    return nullptr;
}

void Subprocess::WaitForExit() {
    int exit_code = 1;

    if (process_) {
        WaitForSingleObject(process_, INFINITE);
        DWORD code = 1;
        if (GetExitCodeProcess(process_, &code)) {
            exit_code = static_cast<int>(code);
        }
        CloseHandle(process_);
        process_ = nullptr;
    }

    if (protocol_sfd_ != -1) {
        output_->data()[0] = static_cast<char>(exit_code);
        if (!output_->Write(ShellProtocol::kIdExit, 1)) {
            PLOG(ERROR) << "failed to write the exit code packet";
        }
        protocol_sfd_.reset(-1);
    }
}

}  // namespace

// Create a socketpair containing the error. Upstream uses Pipe(), but on
// Windows adb_poll() cannot watch pipes, and the caller feeds this fd to the
// same local-socket machinery as any other service.
unique_fd ReportError(SubprocessProtocol protocol, const std::string& message) {
    int sockets[2];
    if (adb_socketpair(sockets) < 0) {
        PLOG(ERROR) << "failed to create socketpair to report error";
        return unique_fd{};
    }
    unique_fd read{sockets[0]};
    unique_fd write{sockets[1]};

    std::string buf = android::base::StringPrintf("error: %s\n", message.c_str());
    if (protocol == SubprocessProtocol::kShell) {
        ShellProtocol::Id id = ShellProtocol::kIdStderr;
        uint32_t length = buf.length();
        WriteFdExactly(write.get(), &id, sizeof(id));
        WriteFdExactly(write.get(), &length, sizeof(length));
    }

    WriteFdExactly(write.get(), buf.data(), buf.length());

    if (protocol == SubprocessProtocol::kShell) {
        ShellProtocol::Id id = ShellProtocol::kIdExit;
        uint32_t length = 1;
        char exit_code = 126;
        WriteFdExactly(write.get(), &id, sizeof(id));
        WriteFdExactly(write.get(), &length, sizeof(length));
        WriteFdExactly(write.get(), &exit_code, sizeof(exit_code));
    }

    return read;
}

unique_fd StartSubprocess(std::string name, const char* terminal_type, SubprocessType type,
                          SubprocessProtocol protocol) {
    // There are no PTYs here: kPty degrades to raw pipes.
    (void)terminal_type;
    (void)type;
    return StartSubprocess(std::move(name), terminal_type, type, protocol, false, protocol,
                           nullptr);
}

unique_fd StartSubprocess(std::string name, const char* terminal_type, SubprocessType type,
                          SubprocessProtocol protocol, bool make_pty_raw,
                          SubprocessProtocol error_protocol, unique_fd* error_fd) {
    (void)terminal_type;
    (void)type;
    (void)make_pty_raw;

    D("starting subprocess (protocol=%s): '%s'",
      protocol == SubprocessProtocol::kNone ? "none" : "shell", name.c_str());

    auto subprocess = std::make_unique<Subprocess>(std::move(name), protocol);

    std::string error;
    if (!subprocess->Start(&error)) {
        LOG(ERROR) << "failed to start subprocess: " << error;
        unique_fd err = ReportError(error_protocol, error);
        if (error_fd) *error_fd = std::move(err);
        return {};
    }

    unique_fd local_socket(subprocess->ReleaseLocalSocket());
    Subprocess::StartThread(std::move(subprocess));
    return local_socket;
}

unique_fd StartCommandInProcess(std::string name, Command command, SubprocessProtocol protocol) {
    // adbd on a Windows host has no in-process commands (they are all Android
    // services), and there is no fork/thread-child plumbing to give them
    // adb-fd-shaped stdio. Report it the way any other unsupported service is.
    (void)command;
    (void)name;
    return ReportError(protocol, "in-process commands are not supported on Windows");
}
