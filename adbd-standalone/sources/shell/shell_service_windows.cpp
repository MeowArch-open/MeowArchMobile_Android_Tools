/*
 * shell_service_windows.cpp — StartSubprocess()/StartCommandInProcess() for a
 * mingw-w64 build of adbd.
 *
 * Upstream daemon/shell_service.cpp is built around fork(), pty(7) and Unix
 * pipes, none of which exist on Windows:
 *
 *   * there is no fork, so the child is a CreateProcessW() of the shell;
 *   * console programs expect real stdio handles. The child is therefore
 *     given anonymous pipes (never SOCKET handles: conhost-backed shells treat
 *     a socket as a console-less oddity and stall), and an interactive prompt
 *     gets a ConPTY pseudo console (Windows 10 1809+) so echo, line editing
 *     and window size work. Without ConPTY it falls back to plain pipes;
 *   * adb_poll() on Windows only understands adb sockets (WSAPoll cannot watch
 *     pipes at all — it fills POLLNVAL for them), so threads bridge the pipes
 *     to adb_socketpair()s that the daemon's poller and local-socket machinery
 *     do understand.
 *
 * The shell is PowerShell: pwsh.exe (PowerShell 7) when installed — UTF-8
 * without a console and native exit codes that propagate — else Windows
 * PowerShell 5.1, else cmd.exe. ADBD_SHELL overrides the choice. Commands run
 * through `-EncodedCommand`, so no second parser ever sees the client's
 * quoting, and stderr is merged into stdout: PowerShell's non-interactive
 * stderr is CLIXML, not displayable text.
 *
 * The shell protocol keeps upstream's shape: a socketpair carries
 * kIdStdout/kIdStderr/kIdExit to the client, and kIdStdin/kIdWindowSizeChange
 * reach the child. Without the protocol the relay socketpair is handed to the
 * local-socket machinery.
 */

#define TRACE_TAG SHELL

#include "sysdeps.h"

#include "daemon/shell_service.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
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

// ConPTY (Windows 10 1809) is not in every SDK this builds against, so the
// three entry points are resolved at run time instead of being imported. The
// signatures match consoleapi.h.
using Hpcon = void*;
using CreatePseudoConsoleFn = HRESULT(WINAPI*)(COORD, HANDLE, HANDLE, DWORD, Hpcon*);
using ResizePseudoConsoleFn = HRESULT(WINAPI*)(Hpcon, COORD);
using ClosePseudoConsoleFn = void(WINAPI*)(Hpcon);

// The attribute index behind PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE (22). Some
// mingw-w64 header versions only define the macro for newer _WIN32_WINNT
// targets than this build declares, while the API itself is probed at run
// time anyway.
#ifndef PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE
#define PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE ProcThreadAttributeValue(22, FALSE, TRUE, FALSE)
#endif

struct ConPtyApi {
    CreatePseudoConsoleFn create;
    ResizePseudoConsoleFn resize;
    ClosePseudoConsoleFn close;
};

const ConPtyApi* GetConPty() {
    static ConPtyApi api = {};
    static bool resolved = false;
    if (!resolved) {
        HMODULE kernelbase = GetModuleHandleW(L"kernelbase.dll");
        if (kernelbase != nullptr) {
            api.create = reinterpret_cast<CreatePseudoConsoleFn>(
                    GetProcAddress(kernelbase, "CreatePseudoConsole"));
            api.resize = reinterpret_cast<ResizePseudoConsoleFn>(
                    GetProcAddress(kernelbase, "ResizePseudoConsole"));
            api.close = reinterpret_cast<ClosePseudoConsoleFn>(
                    GetProcAddress(kernelbase, "ClosePseudoConsole"));
        }
        resolved = true;
    }
    return api.create && api.resize && api.close ? &api : nullptr;
}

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
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

std::string Base64Encode(const std::wstring& wide) {
    static const char kAlphabet[] =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const unsigned char* data = reinterpret_cast<const unsigned char*>(wide.data());
    size_t length = wide.size() * sizeof(wchar_t);
    std::string out;
    out.reserve((length + 2) / 3 * 4);
    for (size_t i = 0; i < length; i += 3) {
        uint32_t n = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < length) n |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < length) n |= data[i + 2];
        out.push_back(kAlphabet[(n >> 18) & 63]);
        out.push_back(kAlphabet[(n >> 12) & 63]);
        out.push_back(i + 1 < length ? kAlphabet[(n >> 6) & 63] : '=');
        out.push_back(i + 2 < length ? kAlphabet[n & 63] : '=');
    }
    return out;
}

enum class ShellKind { kPwsh, kPowerShell, kCmd };

bool FileExists(const std::string& path) {
    DWORD attrs = GetFileAttributesA(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

// pwsh (PowerShell 7) is the preferred shell: it writes UTF-8 without a
// console and its native commands' exit codes propagate like a POSIX shell's.
// Windows PowerShell 5.1 is what stock Windows 10 ships, cmd.exe the last
// resort.
ShellKind DetectShell(std::string* exe) {
    const char* override = adb_getenv("ADBD_SHELL");
    if (override != nullptr && override[0] != '\0') {
        // An explicit ADBD_SHELL wins; only its kind still needs guessing.
        std::string lower = override;
        for (char& c : lower) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        *exe = override;
        if (lower.find("pwsh") != std::string::npos) return ShellKind::kPwsh;
        if (lower.find("powershell") != std::string::npos) return ShellKind::kPowerShell;
        return ShellKind::kCmd;
    }

    std::vector<std::string> pwsh_dirs;
    const char* pf = getenv("ProgramFiles");
    if (pf != nullptr && pf[0] != '\0') pwsh_dirs.push_back(std::string(pf) + "\\PowerShell\\7");
    pwsh_dirs.push_back("C:\\Program Files\\PowerShell\\7");
    pwsh_dirs.push_back("C:\\Program Files\\PowerShell\\7-preview");
    pwsh_dirs.push_back("C:\\Program Files\\PowerShell\\6");
    const char* program_data = getenv("ProgramData");
    if (program_data != nullptr && program_data[0] != '\0') {
        pwsh_dirs.push_back(std::string(program_data) + "\\chocolatey\\bin");
    }
    for (const auto& dir : pwsh_dirs) {
        std::string candidate = dir + "\\pwsh.exe";
        if (FileExists(candidate)) {
            *exe = candidate;
            return ShellKind::kPwsh;
        }
    }
    // A pwsh on PATH (winget, Scoop, the MSIX alias) still counts.
    char found[MAX_PATH];
    if (SearchPathA(nullptr, "pwsh.exe", nullptr, sizeof(found), found, nullptr) > 0) {
        *exe = found;
        return ShellKind::kPwsh;
    }

    char windir[MAX_PATH];
    if (GetEnvironmentVariableA("SystemRoot", windir, sizeof(windir)) > 0) {
        *exe = std::string(windir) + "\\System32\\WindowsPowerShell\\v1.0\\powershell.exe";
    } else {
        *exe = "C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe";
    }
    if (FileExists(*exe)) return ShellKind::kPowerShell;

    char comspec[MAX_PATH];
    if (GetEnvironmentVariableA("COMSPEC", comspec, sizeof(comspec)) > 0) {
        *exe = comspec;
    } else {
        *exe = "cmd.exe";
    }
    return ShellKind::kCmd;
}

void CloseHandleIf(HANDLE& h) {
    if (h != nullptr && h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
        h = nullptr;
    }
}

class Subprocess {
  public:
    Subprocess(std::string command, SubprocessType type, SubprocessProtocol protocol)
        : command_(std::move(command)), type_(type), protocol_(protocol) {}

    ~Subprocess() {
        StopPumps();
        if (const ConPtyApi* api = GetConPty()) {
            if (conpty_) api->close(conpty_);
        }
        conpty_ = nullptr;
        CloseHandleIf(conpty_in_);
        CloseHandleIf(conpty_out_);
        CloseHandleIf(child_in_);
        CloseHandleIf(stdout_pipe_);
        CloseHandleIf(stderr_pipe_);
        WaitForExit();
    }

    int ReleaseLocalSocket() { return local_socket_sfd_.release(); }

    DWORD pid() const { return pid_; }

    bool Start(std::string* error);

    static void StartThread(std::unique_ptr<Subprocess> subprocess);

  private:
    bool StartWithConPty(STARTUPINFOEXW* siex, std::string* error);
    bool BuildHandleList(STARTUPINFOEXW* siex, const std::vector<HANDLE>& handles,
                         std::string* error);
    bool ConnectProtocolEndpoints(std::string* error);

    static void ThreadHandler(void* userdata);
    static void OutputHandler(Subprocess* subprocess, HANDLE pipe);

    void PumpOutputPipe(HANDLE pipe, ShellProtocol::Id id);
    void PumpConsoleOutput();
    void RawInputLoop();
    void ProtocolInputLoop();
    void StopPumps();
    void WaitForExit();

    bool Emit(ShellProtocol::Id id, const char* data, size_t length);
    void WriteStdin(const char* data, size_t length);
    void CloseStdin();
    void Resize(int rows, int cols);
    void MaybeResize();
    bool ChildExited() const {
        return process_ == nullptr || WaitForSingleObject(process_, 0) == WAIT_OBJECT_0;
    }

    const std::string command_;
    const SubprocessType type_;
    const SubprocessProtocol protocol_;
    bool started_ = false;
    HANDLE process_ = nullptr;
    DWORD pid_ = 0;
    unique_fd local_socket_sfd_;

    // Client-side relay: for kNone, relay_sfd_ is the far end of the
    // socketpair whose other end goes to the daemon; for kShell it is the
    // protocol socketpair and input_/output_ frame the packets.
    unique_fd relay_sfd_, protocol_sfd_;
    std::unique_ptr<ShellProtocol> input_, output_;
    std::mutex output_mutex_;
    std::atomic<bool> client_gone_{false};

    // Child stdio.
    HANDLE child_in_ = nullptr;
    HANDLE stdout_pipe_ = nullptr;
    HANDLE stderr_pipe_ = nullptr;

    // ConPTY state.
    Hpcon conpty_ = nullptr;
    HANDLE conpty_in_ = nullptr;
    HANDLE conpty_out_ = nullptr;
    std::thread output_thread_;
    std::thread stderr_thread_;
    std::atomic<bool> child_exited_{false};
    bool resize_pending_ = false;
    COORD pending_size_ = {0, 0};
    int rows_ = 24, cols_ = 80;
};

bool Subprocess::BuildHandleList(STARTUPINFOEXW* siex, const std::vector<HANDLE>& handles,
                                 std::string* error) {
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    siex->lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(malloc(size));
    if (siex->lpAttributeList == nullptr) {
        *error = "out of memory for the thread attribute list";
        return false;
    }
    if (!InitializeProcThreadAttributeList(siex->lpAttributeList, 1, 0, &size)) {
        *error = "InitializeProcThreadAttributeList failed";
        return false;
    }
    std::vector<HANDLE> copy = handles;
    if (!UpdateProcThreadAttribute(siex->lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                   copy.data(), copy.size() * sizeof(HANDLE), nullptr,
                                   nullptr)) {
        *error = "UpdateProcThreadAttribute(HANDLE_LIST) failed";
        return false;
    }
    siex->StartupInfo.cb = sizeof(*siex);
    return true;
}

// What a PowerShell command looks like after the session shell has gone.
bool Subprocess::Start(std::string* error) {
    if (command_.empty()) {
        __android_log_security_bswrite(SEC_TAG_ADB_SHELL_INTERACTIVE, "");
    } else {
        __android_log_security_bswrite(SEC_TAG_ADB_SHELL_CMD, command_.c_str());
    }

    std::string exe;
    const ShellKind kind = DetectShell(&exe);
    const bool powershell = kind != ShellKind::kCmd;

    std::wstring wcmd = L"\"" + Utf8ToWide(exe) + L"\"";
    if (powershell) {
        wcmd += L" -NoLogo -NoProfile";
    } else {
        // /q drops the banner, /d skips AutoRun registry commands.
        wcmd += L" /q /d";
    }

    // An interactive prompt wants a real console; commands never do.
    const bool want_conpty =
            (type_ == SubprocessType::kPty && command_.empty() && powershell) ||
            adb_getenv("ADBD_SHELL_CONSOLE") != nullptr;

    STARTUPINFOEXW siex = {};
    siex.StartupInfo.cb = sizeof(siex);

    bool have_conpty = false;
    if (want_conpty) {
        if (StartWithConPty(&siex, error)) {
            have_conpty = true;
        } else {
            // A host without ConPTY (Windows 10 before 1809, wine) still gets
            // a working shell, just without echo or line editing.
            LOG(INFO) << "ConPTY unavailable (" << *error << "); using pipes";
            error->clear();
        }
    }

    if (have_conpty) {
        if (powershell && command_.empty()) {
            // Keep the prompt alive at EOF instead of running the command
            // buffer and exiting.
            wcmd += L" -NoExit";
        } else if (powershell) {
            std::wstring script = L"[Console]::OutputEncoding=[Text.Encoding]::UTF8;" +
                                  Utf8ToWide(command_) +
                                  L"\nif ($null -ne $LASTEXITCODE) { exit $LASTEXITCODE }";
            wcmd += L" -NonInteractive -EncodedCommand " + Utf8ToWide(Base64Encode(script));
        } else if (!command_.empty()) {
            wcmd += L" /s /c \"" + Utf8ToWide(command_) + L"\"";
        }
    } else {
        if (powershell && !command_.empty()) {
            // `-EncodedCommand` hands the script over as UTF-16LE base64, so
            // the client's quoting reaches PowerShell exactly as sent. The
            // trailing statement keeps a native command's exit code unless
            // the command exited itself (what sh -c does on Android).
            std::wstring script = L"[Console]::OutputEncoding=[Text.Encoding]::UTF8;" +
                                  Utf8ToWide(command_) +
                                  L"\nif ($null -ne $LASTEXITCODE) { exit $LASTEXITCODE }";
            wcmd += L" -NonInteractive -EncodedCommand " + Utf8ToWide(Base64Encode(script));
        } else if (!powershell && !command_.empty()) {
            wcmd += L" /s /c \"" + Utf8ToWide(command_) + L"\"";
        }
        // An interactive shell on pipes (no ConPTY) reads its commands from
        // stdin like a REPL: no extra arguments.
    }

    if (have_conpty) {
        PROCESS_INFORMATION pi = {};
        if (!CreateProcessW(nullptr, wcmd.data(), nullptr, nullptr,
                            /*bInheritHandles=*/FALSE,
                            CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                            &siex.StartupInfo, &pi)) {
            *error = android::base::StringPrintf("CreateProcessW(%s) failed: %s", exe.c_str(),
                                                 android::base::SystemErrorCodeToString(
                                                         GetLastError())
                                                         .c_str());
            CloseHandleIf(conpty_in_);
            CloseHandleIf(conpty_out_);
            if (conpty_) {
                if (const ConPtyApi* api = GetConPty()) api->close(conpty_);
                conpty_ = nullptr;
            }
            return false;
        }
        if (siex.lpAttributeList) {
            DeleteProcThreadAttributeList(siex.lpAttributeList);
            free(siex.lpAttributeList);
            siex.lpAttributeList = nullptr;
        }
        CloseHandle(pi.hThread);
        process_ = pi.hProcess;
        pid_ = pi.dwProcessId;
        started_ = true;
    } else {
        // The child's stdio is anonymous pipes, never SOCKET handles.
        HANDLE in_read = nullptr, in_write = nullptr, out_read = nullptr, out_write = nullptr;
        HANDLE err_read = nullptr, err_write = nullptr;
        SECURITY_ATTRIBUTES sa = {sizeof(sa), nullptr, TRUE};
        if (!CreatePipe(&in_read, &in_write, &sa, 64 * 1024) ||
            !CreatePipe(&out_read, &out_write, &sa, 64 * 1024)) {
            *error = android::base::StringPrintf(
                    "CreatePipe failed: %s",
                    android::base::SystemErrorCodeToString(GetLastError()).c_str());
            CloseHandleIf(in_read);
            CloseHandleIf(in_write);
            CloseHandleIf(out_read);
            CloseHandleIf(out_write);
            return false;
        }
        // cmd keeps stderr separate for the shell protocol; PowerShell's
        // non-interactive stderr is CLIXML, so it shares stdout's pipe.
        if (!powershell && protocol_ == SubprocessProtocol::kShell) {
            if (!CreatePipe(&err_read, &err_write, &sa, 64 * 1024)) {
                *error = android::base::StringPrintf(
                        "CreatePipe(stderr) failed: %s",
                        android::base::SystemErrorCodeToString(GetLastError()).c_str());
                CloseHandleIf(in_read);
                CloseHandleIf(in_write);
                CloseHandleIf(out_read);
                CloseHandleIf(out_write);
                return false;
            }
        }
        SetHandleInformation(in_write, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0);
        if (err_read != nullptr) SetHandleInformation(err_read, HANDLE_FLAG_INHERIT, 0);
        child_in_ = in_write;
        stdout_pipe_ = out_read;
        stderr_pipe_ = err_read;

        std::vector<HANDLE> inherit = {in_read, out_write,
                                       err_write != nullptr ? err_write : out_write};
        std::string list_error;
        if (!BuildHandleList(&siex, inherit, &list_error)) {
            *error = list_error;
            CloseHandleIf(in_read);
            CloseHandleIf(out_write);
            CloseHandleIf(err_write);
            CloseHandleIf(child_in_);
            CloseHandleIf(stdout_pipe_);
            CloseHandleIf(stderr_pipe_);
            return false;
        }

        STARTUPINFOW& si = siex.StartupInfo;
        si.dwFlags |= STARTF_USESTDHANDLES;
        si.hStdInput = in_read;
        si.hStdOutput = out_write;
        si.hStdError = err_write != nullptr ? err_write : out_write;

        PROCESS_INFORMATION pi = {};
        if (!CreateProcessW(nullptr, wcmd.data(), nullptr, nullptr,
                            /*bInheritHandles=*/TRUE,
                            CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                            &si, &pi)) {
            *error = android::base::StringPrintf("CreateProcessW(%s) failed: %s", exe.c_str(),
                                                 android::base::SystemErrorCodeToString(
                                                         GetLastError())
                                                         .c_str());
            DeleteProcThreadAttributeList(siex.lpAttributeList);
            free(siex.lpAttributeList);
            CloseHandleIf(in_read);
            CloseHandleIf(out_write);
            CloseHandleIf(err_write);
            CloseHandleIf(child_in_);
            CloseHandleIf(stdout_pipe_);
            CloseHandleIf(stderr_pipe_);
            return false;
        }
        DeleteProcThreadAttributeList(siex.lpAttributeList);
        free(siex.lpAttributeList);
        siex.lpAttributeList = nullptr;
        // Our copies of the child's ends are no longer needed.
        CloseHandleIf(in_read);
        CloseHandleIf(out_write);
        CloseHandleIf(err_write);
        CloseHandle(pi.hThread);
        process_ = pi.hProcess;
        pid_ = pi.dwProcessId;
        started_ = true;
    }

    if (!ConnectProtocolEndpoints(error)) {
        TerminateProcess(process_, 1);
        return false;
    }
    return true;
}

bool Subprocess::StartWithConPty(STARTUPINFOEXW* siex, std::string* error) {
    const ConPtyApi* api = GetConPty();
    if (api == nullptr) {
        *error = "ConPTY is not available (needs Windows 10 1809 or later)";
        return false;
    }

    SECURITY_ATTRIBUTES sa = {sizeof(sa), nullptr, TRUE};
    HANDLE in_read = nullptr, in_write = nullptr, out_read = nullptr, out_write = nullptr;
    if (!CreatePipe(&in_read, &in_write, &sa, 64 * 1024) ||
        !CreatePipe(&out_read, &out_write, &sa, 64 * 1024)) {
        *error = android::base::StringPrintf(
                "CreatePipe failed: %s",
                android::base::SystemErrorCodeToString(GetLastError()).c_str());
        CloseHandleIf(in_read);
        CloseHandleIf(in_write);
        CloseHandleIf(out_read);
        CloseHandleIf(out_write);
        return false;
    }

    Hpcon pty = nullptr;
    HRESULT hr = api->create({static_cast<SHORT>(cols_), static_cast<SHORT>(rows_)}, in_read,
                             out_write, 0, &pty);
    // The console duplicated what it needs; our pipe ends stay private and
    // non-inheritable so a child cannot keep the console alive past adbd.
    CloseHandleIf(in_read);
    CloseHandleIf(out_write);
    if (FAILED(hr)) {
        CloseHandleIf(in_write);
        CloseHandleIf(out_read);
        *error = android::base::StringPrintf("CreatePseudoConsole failed: 0x%08lx",
                                             static_cast<unsigned long>(hr));
        return false;
    }
    SetHandleInformation(in_write, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0);
    conpty_ = pty;
    conpty_in_ = in_write;
    conpty_out_ = out_read;

    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    siex->lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(malloc(size));
    if (siex->lpAttributeList == nullptr ||
        !InitializeProcThreadAttributeList(siex->lpAttributeList, 1, 0, &size)) {
        *error = "InitializeProcThreadAttributeList failed";
        return false;
    }
    if (!UpdateProcThreadAttribute(siex->lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                                   pty, sizeof(pty), nullptr, nullptr)) {
        *error = "UpdateProcThreadAttribute(PSEUDOCONSOLE) failed";
        return false;
    }
    siex->StartupInfo.cb = sizeof(*siex);
    return true;
}

bool Subprocess::ConnectProtocolEndpoints(std::string* error) {
    if (protocol_ == SubprocessProtocol::kNone) {
        if (!CreateSocketpair(&relay_sfd_, &local_socket_sfd_)) {
            *error = android::base::StringPrintf("failed to create the relay socketpair: %s",
                                                 strerror(errno));
            return false;
        }
    } else {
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
    }

    if (conpty_) {
        output_thread_ = std::thread(OutputHandler, this, conpty_out_);
    } else {
        output_thread_ = std::thread(OutputHandler, this, stdout_pipe_);
        if (stderr_pipe_ != nullptr) {
            stderr_thread_ = std::thread(OutputHandler, this, stderr_pipe_);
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
    if (subprocess->protocol_ == SubprocessProtocol::kNone) {
        subprocess->RawInputLoop();
    } else {
        subprocess->ProtocolInputLoop();
    }
    delete subprocess;
}

void Subprocess::OutputHandler(Subprocess* subprocess, HANDLE pipe) {
    adb_thread_setname(android::base::StringPrintf("shell out %lu", subprocess->pid()));
    if (subprocess->conpty_) {
        subprocess->PumpConsoleOutput();
    } else {
        ShellProtocol::Id id = (pipe == subprocess->stderr_pipe_) ? ShellProtocol::kIdStderr
                                                                  : ShellProtocol::kIdStdout;
        subprocess->PumpOutputPipe(pipe, id);
    }
}

bool Subprocess::Emit(ShellProtocol::Id id, const char* data, size_t length) {
    if (protocol_ == SubprocessProtocol::kShell) {
        // ShellProtocol::Write sends whatever sits in its own buffer, so the
        // payload has to be copied into data() first. Upstream's PassOutput
        // reads straight into output_protocol_->data(); our data comes from a
        // pipe, so copy it here.
        std::lock_guard<std::mutex> lock(output_mutex_);
        if (length > output_->data_capacity()) length = output_->data_capacity();
        memcpy(output_->data(), data, length);
        return output_->Write(id, length);
    }
    return WriteFdExactly(relay_sfd_, data, static_cast<int>(length));
}

// Reads a child pipe without blocking on a grandchild that inherited the write
// end: PeekNamedPipe tells us whether anything is there, and once the shell
// itself has exited and the pipe is drained we stop.
void Subprocess::PumpOutputPipe(HANDLE pipe, ShellProtocol::Id id) {
    std::vector<char> buffer(64 * 1024);
    for (;;) {
        DWORD available = 0;
        if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) break;
        if (available == 0) {
            if (child_exited_) {
                // The shell has exited and its data is in the pipe already.
                break;
            }
            Sleep(5);
            continue;
        }
        DWORD to_read = static_cast<DWORD>(std::min<size_t>(available, buffer.size()));
        DWORD bytes = 0;
        if (!ReadFile(pipe, buffer.data(), to_read, &bytes, nullptr) || bytes == 0) break;
        if (!Emit(id, buffer.data(), bytes)) {
            client_gone_ = true;
            break;
        }
    }
}

void Subprocess::PumpConsoleOutput() {
    std::vector<char> buffer(64 * 1024);
    for (;;) {
        DWORD bytes = 0;
        if (!ReadFile(conpty_out_, buffer.data(), static_cast<DWORD>(buffer.size()), &bytes,
                      nullptr) ||
            bytes == 0) {
            break;
        }
        if (!Emit(ShellProtocol::kIdStdout, buffer.data(), bytes)) {
            client_gone_ = true;
            break;
        }
    }
}

void Subprocess::WriteStdin(const char* data, size_t length) {
    HANDLE in = conpty_ ? conpty_in_ : child_in_;
    if (in == nullptr) return;
    while (length > 0) {
        DWORD written = 0;
        if (!WriteFile(in, data, static_cast<DWORD>(length), &written, nullptr) ||
            written == 0) {
            return;
        }
        data += written;
        length -= written;
    }
}

void Subprocess::CloseStdin() {
    if (conpty_) {
        // A console cannot half-close; Ctrl-Z is its end-of-stream character
        // at a PowerShell prompt.
        const char eof = '\x1a';
        WriteStdin(&eof, 1);
    } else {
        CloseHandleIf(child_in_);
    }
}

void Subprocess::Resize(int rows, int cols) {
    if (rows <= 0 || cols <= 0 || (rows_ == rows && cols_ == cols)) return;
    rows_ = rows;
    cols_ = cols;
    if (conpty_ == nullptr) return;
    pending_size_ = {static_cast<SHORT>(cols), static_cast<SHORT>(rows)};
    resize_pending_ = true;
    MaybeResize();
}

void Subprocess::MaybeResize() {
    if (!resize_pending_ || conpty_ == nullptr) return;
    resize_pending_ = false;
    if (const ConPtyApi* api = GetConPty()) {
        api->resize(conpty_, pending_size_);
    }
}

// Stop the output pumps. For a console, closing the pseudo console is what
// makes its output pipe reach EOF (the console, not the shell, holds the write
// end). If the client is already gone nobody drains the console, so drop our
// read end first — otherwise ClosePseudoConsole can block on a full pipe.
void Subprocess::StopPumps() {
    child_exited_ = true;
    Hpcon pty = conpty_;
    conpty_ = nullptr;
    std::thread closer;
    if (pty != nullptr) {
        if (client_gone_) {
            CloseHandleIf(conpty_out_);
        }
        if (const ConPtyApi* api = GetConPty()) {
            closer = std::thread([api, pty] { api->close(pty); });
        }
    }
    if (output_thread_.joinable()) output_thread_.join();
    if (stderr_thread_.joinable()) stderr_thread_.join();
    if (closer.joinable()) closer.join();
}

void Subprocess::RawInputLoop() {
    std::vector<char> buffer(64 * 1024);
    while (!ChildExited()) {
        adb_pollfd pfd = {.fd = relay_sfd_.get(), .events = POLLIN};
        int r = adb_poll(&pfd, 1, 50);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) continue;
        if (pfd.revents & POLLIN) {
            int bytes = adb_read(relay_sfd_, buffer.data(), buffer.size());
            if (bytes < 0) {
                if (errno == EAGAIN || errno == EINTR) continue;
                client_gone_ = true;
                break;
            }
            if (bytes == 0) break;
            WriteStdin(buffer.data(), bytes);
        } else if (pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) {
            client_gone_ = true;
            break;
        }
    }
    StopPumps();
    // Half-close the client's stream so the daemon sees the session end.
    if (relay_sfd_ != -1) adb_shutdown(relay_sfd_);
}

void Subprocess::ProtocolInputLoop() {
    while (!ChildExited()) {
        MaybeResize();
        adb_pollfd pfd = {.fd = protocol_sfd_.get(), .events = POLLIN};
        int r = adb_poll(&pfd, 1, 50);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) continue;
        if (pfd.revents & POLLIN) {
            if (!input_->Read()) {
                client_gone_ = true;
                break;
            }
            switch (input_->id()) {
                case ShellProtocol::kIdWindowSizeChange: {
                    int rows, cols, x_pixels, y_pixels;
                    if (sscanf(input_->data(), "%dx%d,%dx%d", &rows, &cols, &x_pixels,
                               &y_pixels) == 4) {
                        Resize(rows, cols);
                    }
                    break;
                }
                case ShellProtocol::kIdStdin:
                    WriteStdin(input_->data(), input_->data_length());
                    break;
                case ShellProtocol::kIdCloseStdin:
                    CloseStdin();
                    break;
                default:
                    break;
            }
        } else if (pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) {
            client_gone_ = true;
            break;
        }
    }
    if (client_gone_ && !ChildExited()) {
        // The client is gone; terminate the child (the Windows equivalent of
        // the SIGHUP upstream sends).
        TerminateProcess(process_, 1);
    }
    StopPumps();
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
        std::lock_guard<std::mutex> lock(output_mutex_);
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
    return StartSubprocess(std::move(name), terminal_type, type, protocol, false, protocol,
                           nullptr);
}

unique_fd StartSubprocess(std::string name, const char* terminal_type, SubprocessType type,
                          SubprocessProtocol protocol, bool make_pty_raw,
                          SubprocessProtocol error_protocol, unique_fd* error_fd) {
    (void)terminal_type;
    (void)make_pty_raw;

    D("starting subprocess (type=%s, protocol=%s): '%s'",
      type == SubprocessType::kRaw ? "raw" : "pty",
      protocol == SubprocessProtocol::kNone ? "none" : "shell", name.c_str());

    auto subprocess = std::make_unique<Subprocess>(std::move(name), type, protocol);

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
