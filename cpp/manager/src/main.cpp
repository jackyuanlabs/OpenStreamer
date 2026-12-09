// OpenStreamerManager - per-machine agent. Connects to the API Service, supervises the local
// OpenStreamer worker processes.
//
//   OpenStreamerManager [--config manager.json] [--log-level info]

#include <atomic>
#include <condition_variable>
#include <csignal>
#include <iostream>
#include <mutex>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#endif

#include <spdlog/spdlog.h>

#include "Config.h"
#include "NodeClient.h"
#include "Supervisor.h"
#include "WorkerServer.h"
#include "openstreamer/Platform.h"
#include "openstreamer/Util.h"

namespace os = openstreamer;
using namespace openstreamer::manager;
namespace fs = std::filesystem;

namespace {

std::mutex g_exitMutex;
std::condition_variable g_exitCv;
std::atomic<bool> g_exit{false};

void requestExit() {
    g_exit = true;
    g_exitCv.notify_all();
}

#ifdef _WIN32
BOOL WINAPI consoleHandler(DWORD type) {
    requestExit();
    // For close/logoff/shutdown Windows kills us when the handler returns: give main() time.
    if (type == CTRL_CLOSE_EVENT || type == CTRL_SHUTDOWN_EVENT || type == CTRL_LOGOFF_EVENT) {
        std::this_thread::sleep_for(std::chrono::seconds(5));
    }
    return TRUE;
}
#else
void signalHandler(int) {
    g_exit = true;  // notify_all is not async-signal-safe; the main loop polls the flag
}
#endif

// Launches OpenStreamer workers with the per-worker token in the environment (not argv, which
// other local users can read) and stdout/stderr appended to logs/<stream id>.log.
class WorkerLauncher final : public ProcessLauncher {
public:
    WorkerLauncher(const ManagerConfig& config) : config_(config) {}
    void setManagerAddress(std::string address) { managerAddress_ = std::move(address); }

    std::unique_ptr<os::platform::ChildProcess> launch(const LaunchRequest& req) override {
        const fs::path log = config_.logDir / (req.streamId + ".log");
        rotate(log);
        os::platform::SpawnOptions o;
        o.executable = config_.workerPath;
        o.args = {"--manager", managerAddress_, "--worker-id", req.workerId, "--log-level", config_.workerLogLevel};
        o.extraEnv = {{"OPENSTREAMER_TOKEN", req.token}};
        o.logFile = log;
        return os::platform::spawnChild(o);
    }

private:
    static void rotate(const fs::path& log) {
        std::error_code ec;
        if (fs::exists(log, ec) && fs::file_size(log, ec) > 10 * 1024 * 1024) {
            fs::path old = log;
            old += ".1";
            fs::remove(old, ec);
            fs::rename(log, old, ec);
        }
    }

    const ManagerConfig& config_;
    std::string managerAddress_;
};

}  // namespace

int run(const fs::path& configPath, const std::string& logLevel) {
    os::initLogging("manager", spdlog::level::from_str(logLevel));

    ManagerConfig config;
    try {
        config = loadConfig(configPath);
    } catch (const std::exception& e) {
        spdlog::error("{}", e.what());
        return 1;
    }
    // Two managers with the same node id would both run every stream of that node (and fight
    // over its listener ports), so refuse to start a second one on this machine.
    std::unique_ptr<os::platform::InstanceLock> instanceLock;
    try {
        instanceLock = os::platform::tryAcquireInstanceLock("manager-" + config.nodeId);
    } catch (const std::exception& e) {
        spdlog::error("cannot create the single-instance lock: {}", e.what());
        return 1;
    }
    if (!instanceLock) {
        spdlog::error("another OpenStreamerManager for node '{}' is already running on this machine; "
                      "stop it first (or give this one its own nodeId)",
                      config.nodeId);
        return 1;
    }
    if (!fs::exists(config.workerPath)) {
        spdlog::error("worker executable not found: {}", os::platform::pathToUtf8(config.workerPath));
        return 1;
    }
    std::error_code ec;
    fs::create_directories(config.logDir, ec);
    spdlog::info("OpenStreamerManager {} node '{}', media root {}, max {} streams", OPENSTREAMER_VERSION,
                 config.nodeId, os::platform::pathToUtf8(config.supervisor.mediaRoot), config.supervisor.maxStreams);

    WorkerLauncher launcher(config);
    NodeClient node(config);
    Supervisor supervisor(config.supervisor, launcher, node);
    node.setSupervisor(&supervisor);

    WorkerServer workerServer(supervisor);
    int port = 0;
    try {
        port = workerServer.start(config.workerListen);
    } catch (const std::exception& e) {
        spdlog::error("{}", e.what());
        return 1;
    }
    launcher.setManagerAddress("127.0.0.1:" + std::to_string(port));

#ifdef _WIN32
    SetConsoleCtrlHandler(consoleHandler, TRUE);
#else
    std::signal(SIGINT, signalHandler);
    std::signal(SIGTERM, signalHandler);
#endif

    node.start();
    {
        std::unique_lock lock(g_exitMutex);
        while (!g_exit) {
            g_exitCv.wait_for(lock, std::chrono::milliseconds(200));
            lock.unlock();
            supervisor.tick();
            lock.lock();
        }
    }

    spdlog::info("shutting down");
    // Disconnect from the API first: the streams stay "desired" there and are relaunched when
    // this node comes back, instead of being reported as stopped.
    node.stop();
    supervisor.shutdown(config.supervisor.stopTimeout);
    workerServer.shutdown();
    spdlog::info("bye");
    spdlog::shutdown();
    return 0;
}

int realMain(const std::vector<std::string>& argv) {
    fs::path configPath = os::platform::executableDir() / "manager.json";
    std::string logLevel = "info";
    for (size_t i = 1; i < argv.size(); ++i) {
        if (argv[i] == "--config" && i + 1 < argv.size()) {
            configPath = os::platform::utf8ToPath(argv[++i]);
        } else if (argv[i] == "--log-level" && i + 1 < argv.size()) {
            logLevel = argv[++i];
        } else if (argv[i] == "--version") {
            std::cout << OPENSTREAMER_VERSION << "\n";
            return 0;
        } else {
            std::cerr << "Usage: OpenStreamerManager [--config manager.json] [--log-level debug|info|warn]\n";
            return 1;
        }
    }
    return run(configPath, logLevel);
}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    std::vector<std::string> args;
    for (int i = 0; i < argc; ++i) args.push_back(os::platform::wideToUtf8(argv[i]));
    return realMain(args);
}
#else
int main(int argc, char** argv) { return realMain(std::vector<std::string>(argv, argv + argc)); }
#endif
