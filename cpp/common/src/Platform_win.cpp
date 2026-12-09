#include <windows.h>

#include <cctype>
#include <mutex>
#include <system_error>
#include <thread>

#include "openstreamer/Platform.h"

namespace openstreamer::platform {

namespace {

[[noreturn]] void throwLastError(const char* what) {
    throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), what);
}

// One job for all children; KILL_ON_JOB_CLOSE makes Windows terminate every child when the
// last handle closes, i.e. when this process exits for any reason (including a crash).
HANDLE childJob() {
    static HANDLE job = [] {
        HANDLE h = CreateJobObjectW(nullptr, nullptr);
        if (!h) throwLastError("CreateJobObject");
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(h, JobObjectExtendedLimitInformation, &info, sizeof(info))) {
            throwLastError("SetInformationJobObject");
        }
        return h;  // intentionally never closed
    }();
    return job;
}

// Quoting per the rules used by CommandLineToArgvW / the MSVC CRT.
void appendQuoted(std::wstring& cmd, const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        cmd += arg;
        return;
    }
    cmd += L'"';
    for (auto it = arg.begin();; ++it) {
        size_t backslashes = 0;
        while (it != arg.end() && *it == L'\\') {
            ++it;
            ++backslashes;
        }
        if (it == arg.end()) {
            cmd.append(backslashes * 2, L'\\');
            break;
        }
        if (*it == L'"') {
            cmd.append(backslashes * 2 + 1, L'\\');
        } else {
            cmd.append(backslashes, L'\\');
        }
        cmd += *it;
    }
    cmd += L'"';
}

std::wstring buildEnvironment(const std::vector<std::pair<std::string, std::string>>& extra) {
    std::vector<std::wstring> names;
    for (const auto& [k, v] : extra) names.push_back(utf8ToWide(k));

    std::wstring block;
    LPWCH env = GetEnvironmentStringsW();
    for (LPWCH p = env; *p; p += wcslen(p) + 1) {
        std::wstring entry(p);
        const auto eq = entry.find(L'=', 1);  // entries like "=C:=C:\" start with '='
        const std::wstring name = entry.substr(0, eq);
        bool overridden = false;
        for (const auto& n : names) {
            if (_wcsicmp(n.c_str(), name.c_str()) == 0) overridden = true;
        }
        if (!overridden) {
            block += entry;
            block += L'\0';
        }
    }
    FreeEnvironmentStringsW(env);
    for (const auto& [k, v] : extra) {
        block += utf8ToWide(k) + L"=" + utf8ToWide(v);
        block += L'\0';
    }
    block += L'\0';
    return block;
}

class WinChildProcess final : public ChildProcess {
public:
    WinChildProcess(HANDLE process, uint32_t pid) : process_(process), pid_(pid) {}
    ~WinChildProcess() override { CloseHandle(process_); }

    uint32_t pid() const override { return pid_; }

    bool hasExited() override { return WaitForSingleObject(process_, 0) == WAIT_OBJECT_0; }

    std::optional<int> exitCode() override {
        if (!hasExited()) return std::nullopt;
        DWORD code = 0;
        GetExitCodeProcess(process_, &code);
        return static_cast<int>(code);
    }

    void kill() override {
        if (!hasExited()) TerminateProcess(process_, 137);
    }

    bool waitFor(std::chrono::milliseconds timeout) override {
        return WaitForSingleObject(process_, static_cast<DWORD>(timeout.count())) == WAIT_OBJECT_0;
    }

private:
    HANDLE process_;
    uint32_t pid_;
};

struct HandleGuard {
    HANDLE h = INVALID_HANDLE_VALUE;
    ~HandleGuard() {
        if (h != INVALID_HANDLE_VALUE && h != nullptr) CloseHandle(h);
    }
};

}  // namespace

std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string wideToUtf8(const std::wstring& s) {
    if (s.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0,
                                      nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr,
                        nullptr);
    return out;
}

std::string pathToUtf8(const std::filesystem::path& p) { return wideToUtf8(p.wstring()); }
std::filesystem::path utf8ToPath(const std::string& s) { return std::filesystem::path(utf8ToWide(s)); }

std::unique_ptr<ChildProcess> spawnChild(const SpawnOptions& options) {
    std::wstring cmd;
    appendQuoted(cmd, options.executable.wstring());
    for (const auto& a : options.args) {
        cmd += L' ';
        appendQuoted(cmd, utf8ToWide(a));
    }
    std::wstring env = buildEnvironment(options.extraEnv);

    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    std::error_code ec;
    std::filesystem::create_directories(options.logFile.parent_path(), ec);
    HandleGuard log{CreateFileW(options.logFile.c_str(), FILE_APPEND_DATA,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa,
                                OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (log.h == INVALID_HANDLE_VALUE) throwLastError("open worker log file");
    HandleGuard nul{CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                                OPEN_EXISTING, 0, nullptr)};
    if (nul.h == INVALID_HANDLE_VALUE) throwLastError("open NUL");

    // Restrict inheritance to exactly these handles (the manager has sockets etc. open).
    HANDLE inherit[] = {log.h, nul.h};
    SIZE_T attrSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
    std::vector<unsigned char> attrBuf(attrSize);
    auto attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
    if (!InitializeProcThreadAttributeList(attrs, 1, 0, &attrSize)) {
        throwLastError("InitializeProcThreadAttributeList");
    }
    struct AttrGuard {
        LPPROC_THREAD_ATTRIBUTE_LIST a;
        ~AttrGuard() { DeleteProcThreadAttributeList(a); }
    } attrGuard{attrs};
    if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit,
                                   sizeof(inherit), nullptr, nullptr)) {
        throwLastError("UpdateProcThreadAttribute");
    }

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = nul.h;
    si.StartupInfo.hStdOutput = log.h;
    si.StartupInfo.hStdError = log.h;
    si.lpAttributeList = attrs;

    PROCESS_INFORMATION pi{};
    const DWORD flags = CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT |
                        EXTENDED_STARTUPINFO_PRESENT;
    const std::wstring workDir = options.executable.parent_path().wstring();
    if (!CreateProcessW(options.executable.c_str(), cmd.data(), nullptr, nullptr, TRUE, flags,
                        env.data(), workDir.empty() ? nullptr : workDir.c_str(),
                        &si.StartupInfo, &pi)) {
        throwLastError("CreateProcess");
    }
    // Join the job before the first instruction runs, so it can never escape supervision.
    if (!AssignProcessToJobObject(childJob(), pi.hProcess)) {
        const DWORD err = GetLastError();
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        throw std::system_error(static_cast<int>(err), std::system_category(), "AssignProcessToJobObject");
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    return std::make_unique<WinChildProcess>(pi.hProcess, pi.dwProcessId);
}

namespace {

class WinInstanceLock final : public InstanceLock {
public:
    explicit WinInstanceLock(HANDLE h) : handle_(h) {}
    ~WinInstanceLock() override { CloseHandle(handle_); }

private:
    HANDLE handle_;
};

}  // namespace

std::unique_ptr<InstanceLock> tryAcquireInstanceLock(const std::string& name) {
    std::string safe;
    for (char c : name) safe += (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.') ? c : '_';
    // "Local\": the current logon session. Not inheritable, so workers never hold it.
    const std::wstring wname = L"Local\\OpenStreamer-" + utf8ToWide(safe);
    HANDLE h = CreateMutexW(nullptr, FALSE, wname.c_str());
    if (!h) throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "CreateMutexW");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(h);
        return nullptr;
    }
    return std::make_unique<WinInstanceLock>(h);
}

uint32_t currentPid() { return GetCurrentProcessId(); }

std::string hostname() {
    wchar_t buf[256];
    DWORD size = 256;
    if (!GetComputerNameExW(ComputerNameDnsHostname, buf, &size)) return "unknown";
    return wideToUtf8(std::wstring(buf, size));
}

std::filesystem::path executableDir() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n < buf.size()) {
            buf.resize(n);
            break;
        }
        buf.resize(buf.size() * 2);
    }
    return std::filesystem::path(buf).parent_path();
}

SystemMetrics MetricsSampler::sample() {
    SystemMetrics m;
    m.cpuCores = std::thread::hardware_concurrency();

    FILETIME idle, kernel, user;
    if (GetSystemTimes(&idle, &kernel, &user)) {
        auto u64 = [](FILETIME f) { return (uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
        const uint64_t idleT = u64(idle);
        const uint64_t total = u64(kernel) + u64(user);  // kernel time includes idle time
        if (prevTotal_ != 0 && total > prevTotal_) {
            const double dTotal = double(total - prevTotal_);
            const double dIdle = double(idleT - prevIdle_);
            m.cpuPercent = 100.0 * (1.0 - dIdle / dTotal);
        }
        prevIdle_ = idleT;
        prevTotal_ = total;
    }

    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    if (GlobalMemoryStatusEx(&mem)) {
        m.memoryTotalBytes = mem.ullTotalPhys;
        m.memoryUsedBytes = mem.ullTotalPhys - mem.ullAvailPhys;
    }
    return m;
}

}  // namespace openstreamer::platform
