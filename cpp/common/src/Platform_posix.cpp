// POSIX implementation (Linux containers). Not built on Windows.
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

#include <cctype>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <sstream>
#include <system_error>
#include <thread>

#include "openstreamer/Platform.h"

extern char** environ;

namespace openstreamer::platform {

namespace {

class PosixChildProcess final : public ChildProcess {
public:
    explicit PosixChildProcess(pid_t pid) : pid_(pid) {}

    uint32_t pid() const override { return static_cast<uint32_t>(pid_); }

    bool hasExited() override {
        if (exited_) return true;
        int status = 0;
        const pid_t r = waitpid(pid_, &status, WNOHANG);
        if (r == pid_) {
            exited_ = true;
            code_ = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        }
        return exited_;
    }

    std::optional<int> exitCode() override {
        if (!hasExited()) return std::nullopt;
        return code_;
    }

    void kill() override {
        if (!hasExited()) ::kill(-pid_, SIGKILL);  // whole process group
    }

    bool waitFor(std::chrono::milliseconds timeout) override {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (!hasExited()) {
            if (std::chrono::steady_clock::now() >= deadline) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return true;
    }

private:
    pid_t pid_;
    bool exited_ = false;
    int code_ = 0;
};

}  // namespace

std::string pathToUtf8(const std::filesystem::path& p) { return p.string(); }
std::filesystem::path utf8ToPath(const std::string& s) { return std::filesystem::path(s); }

std::unique_ptr<ChildProcess> spawnChild(const SpawnOptions& options) {
    std::error_code ec;
    std::filesystem::create_directories(options.logFile.parent_path(), ec);
    const int logFd = ::open(options.logFile.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0640);
    if (logFd < 0) throw std::system_error(errno, std::generic_category(), "open worker log file");

    std::vector<std::string> argStore;
    argStore.push_back(options.executable.string());
    for (const auto& a : options.args) argStore.push_back(a);
    std::vector<char*> argv;
    for (auto& a : argStore) argv.push_back(a.data());
    argv.push_back(nullptr);

    const pid_t parent = getpid();
    const pid_t pid = fork();
    if (pid < 0) {
        ::close(logFd);
        throw std::system_error(errno, std::generic_category(), "fork");
    }
    if (pid == 0) {
        // Child: own process group, die with the parent, stdio -> log file.
        setpgid(0, 0);
#ifdef __linux__
        prctl(PR_SET_PDEATHSIG, SIGKILL);
#endif
        if (getppid() != parent) _exit(127);  // parent died before prctl
        const int nul = ::open("/dev/null", O_RDONLY);
        dup2(nul, 0);
        dup2(logFd, 1);
        dup2(logFd, 2);
        for (int fd = 3; fd < 1024; ++fd) ::close(fd);
        for (const auto& [k, v] : options.extraEnv) setenv(k.c_str(), v.c_str(), 1);
        execv(argStore[0].c_str(), argv.data());
        _exit(127);
    }
    ::close(logFd);
    setpgid(pid, pid);
    return std::make_unique<PosixChildProcess>(pid);
}

namespace {

class PosixInstanceLock final : public InstanceLock {
public:
    explicit PosixInstanceLock(int fd) : fd_(fd) {}
    ~PosixInstanceLock() override { ::close(fd_); }  // releases the flock

private:
    int fd_;
};

}  // namespace

std::unique_ptr<InstanceLock> tryAcquireInstanceLock(const std::string& name) {
    std::string safe;
    for (char c : name) safe += (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.') ? c : '_';
    const auto file = std::filesystem::temp_directory_path() / ("openstreamer-" + safe + ".lock");
    const int fd = ::open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) throw std::system_error(errno, std::generic_category(), "open " + file.string());
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        const int err = errno;
        ::close(fd);
        if (err == EWOULDBLOCK) return nullptr;
        throw std::system_error(err, std::generic_category(), "flock " + file.string());
    }
    return std::make_unique<PosixInstanceLock>(fd);
}

uint32_t currentPid() { return static_cast<uint32_t>(getpid()); }

std::string hostname() {
    char buf[256] = {};
    if (gethostname(buf, sizeof(buf) - 1) != 0) return "unknown";
    return buf;
}

std::filesystem::path executableDir() {
    std::error_code ec;
    auto p = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::filesystem::current_path() : p.parent_path();
}

SystemMetrics MetricsSampler::sample() {
    SystemMetrics m;
    m.cpuCores = std::thread::hardware_concurrency();

    std::ifstream stat("/proc/stat");
    std::string cpu;
    uint64_t user = 0, nice = 0, system = 0, idle = 0, iowait = 0, irq = 0, softirq = 0, steal = 0;
    if (stat >> cpu >> user >> nice >> system >> idle >> iowait >> irq >> softirq >> steal) {
        const uint64_t idleT = idle + iowait;
        const uint64_t total = user + nice + system + idle + iowait + irq + softirq + steal;
        if (prevTotal_ != 0 && total > prevTotal_) {
            m.cpuPercent = 100.0 * (1.0 - double(idleT - prevIdle_) / double(total - prevTotal_));
        }
        prevIdle_ = idleT;
        prevTotal_ = total;
    }

    std::ifstream meminfo("/proc/meminfo");
    std::string key;
    uint64_t value = 0, total = 0, available = 0;
    std::string unit;
    while (meminfo >> key >> value >> unit) {
        if (key == "MemTotal:") total = value * 1024;
        if (key == "MemAvailable:") available = value * 1024;
    }
    m.memoryTotalBytes = total;
    m.memoryUsedBytes = total > available ? total - available : 0;
    return m;
}

}  // namespace openstreamer::platform
