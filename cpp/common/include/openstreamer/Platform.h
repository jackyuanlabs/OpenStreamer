#pragma once
// Thin OS abstraction used by the manager (process supervision, metrics) and the worker.
// Windows is the primary target; the POSIX implementation keeps the code container-ready.

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace openstreamer::platform {

struct SpawnOptions {
    std::filesystem::path executable;
    std::vector<std::string> args;  // UTF-8, without argv[0]
    std::vector<std::pair<std::string, std::string>> extraEnv;
    // stdout and stderr of the child are appended to this file (crash diagnostics). Required.
    std::filesystem::path logFile;
};

// A process started with spawnChild(). Destroying the object does NOT kill the process.
class ChildProcess {
public:
    virtual ~ChildProcess() = default;
    virtual uint32_t pid() const = 0;
    // Non-blocking: has the process exited?
    virtual bool hasExited() = 0;
    // Exit code once exited, std::nullopt while running.
    virtual std::optional<int> exitCode() = 0;
    // Hard kill (TerminateProcess / SIGKILL to the process group). Safe to call repeatedly.
    virtual void kill() = 0;
    // Waits until exit or timeout; returns true if exited.
    virtual bool waitFor(std::chrono::milliseconds timeout) = 0;
};

// Starts a child process. Every child is bound to this process' lifetime: if this process
// dies, the OS kills the children (Windows Job Object with KILL_ON_JOB_CLOSE, Linux
// PR_SET_PDEATHSIG). The child inherits no handles other than its stdio.
// Throws std::system_error on failure.
std::unique_ptr<ChildProcess> spawnChild(const SpawnOptions& options);

// Held for as long as the object lives; the OS releases it if the process dies.
class InstanceLock {
public:
    virtual ~InstanceLock() = default;
};

// Machine-local "only one process may run with this name" lock (Windows named mutex in the
// session namespace, POSIX flock on a file in the temp directory). Returns nullptr if another
// process already holds it. `name` may contain any characters; it is sanitised.
std::unique_ptr<InstanceLock> tryAcquireInstanceLock(const std::string& name);

uint32_t currentPid();
std::string hostname();
std::filesystem::path executableDir();

struct SystemMetrics {
    double cpuPercent = 0;  // whole machine, since the previous sample
    uint64_t memoryUsedBytes = 0;
    uint64_t memoryTotalBytes = 0;
    uint32_t cpuCores = 0;
};

// Keeps the previous CPU counters so successive calls report utilisation over the interval.
class MetricsSampler {
public:
    SystemMetrics sample();

private:
    uint64_t prevIdle_ = 0;
    uint64_t prevTotal_ = 0;
};

#ifdef _WIN32
std::wstring utf8ToWide(const std::string& s);
std::string wideToUtf8(const std::wstring& s);
#endif

// UTF-8 representation of a path on every platform.
std::string pathToUtf8(const std::filesystem::path& p);
std::filesystem::path utf8ToPath(const std::string& s);

}  // namespace openstreamer::platform
