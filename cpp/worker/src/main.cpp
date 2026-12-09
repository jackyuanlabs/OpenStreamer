// OpenStreamer.exe - one live stream per process.
//
//   Managed (spawned by OpenStreamerManager):
//     OpenStreamer --manager 127.0.0.1:50071 --worker-id <uuid>     (token in OPENSTREAMER_TOKEN)
//   Standalone (debugging without a manager):
//     OpenStreamer --config stream.json                               (protobuf JSON StreamConfig)

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

#include <google/protobuf/util/json_util.h>
#include <spdlog/spdlog.h>

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/log.h>
}

#include "ControlClient.h"
#include "FfmpegLog.h"
#include "Pipeline.h"
#include "WorkerStatus.h"
#include "openstreamer/Platform.h"
#include "openstreamer/Util.h"

namespace os = openstreamer;
namespace v1 = openstreamer::v1;
using namespace openstreamer::worker;

namespace {

struct Args {
    std::string manager;
    std::string workerId;
    std::string configFile;
    std::string logLevel = "info";
};

void printUsage() {
    std::cerr << "OpenStreamer " << OPENSTREAMER_VERSION << "\n"
              << "Usage:\n"
              << "  OpenStreamer --manager <host:port> --worker-id <id>   (token in env OPENSTREAMER_TOKEN)\n"
              << "  OpenStreamer --config <stream.json>                   (standalone)\n"
              << "Options: --log-level trace|debug|info|warn|error\n";
}

bool parseArgs(const std::vector<std::string>& argv, Args& args) {
    for (size_t i = 1; i < argv.size(); ++i) {
        const std::string& a = argv[i];
        auto next = [&](std::string& out) {
            if (i + 1 >= argv.size()) return false;
            out = argv[++i];
            return true;
        };
        if (a == "--manager") {
            if (!next(args.manager)) return false;
        } else if (a == "--worker-id") {
            if (!next(args.workerId)) return false;
        } else if (a == "--config") {
            if (!next(args.configFile)) return false;
        } else if (a == "--log-level") {
            if (!next(args.logLevel)) return false;
        } else if (a == "--version") {
            std::cout << OPENSTREAMER_VERSION << " (libavformat " << LIBAVFORMAT_IDENT << ")\n";
            std::exit(0);
        } else {
            return false;
        }
    }
    return !args.configFile.empty() || (!args.manager.empty() && !args.workerId.empty());
}

void logTo(v1::LogLevel level, const std::string& msg) {
    switch (level) {
        case v1::LOG_LEVEL_ERROR: spdlog::error(msg); break;
        case v1::LOG_LEVEL_WARNING: spdlog::warn(msg); break;
        case v1::LOG_LEVEL_DEBUG: spdlog::debug(msg); break;
        default: spdlog::info(msg); break;
    }
}

// Periodic task on its own thread, stoppable without waiting for the full interval.
class Ticker {
public:
    Ticker(std::chrono::milliseconds interval, std::function<void()> fn)
        : thread_([this, interval, fn = std::move(fn)] {
              std::unique_lock lock(m_);
              while (!cv_.wait_for(lock, interval, [this] { return stop_; })) {
                  lock.unlock();
                  fn();
                  lock.lock();
              }
          }) {}
    ~Ticker() { stop(); }
    void stop() {
        {
            std::lock_guard lock(m_);
            stop_ = true;
        }
        cv_.notify_all();
        if (thread_.joinable()) thread_.join();
    }

private:
    std::mutex m_;
    std::condition_variable cv_;
    bool stop_ = false;
    std::thread thread_;
};

// Turns the raw counters into per-interval rates.
class StatsCalculator {
public:
    explicit StatsCalculator(const WorkerStatus& s) : s_(s), prevTime_(os::SteadyClock::now()) {}

    v1::StreamStats next() {
        const auto now = os::SteadyClock::now();
        const double secs = std::max(0.001, std::chrono::duration<double>(now - prevTime_).count());
        const uint64_t bytes = s_.bytesOut.load();
        const uint64_t video = s_.videoPacketsOut.load();

        v1::StreamStats st;
        st.set_packets_out(s_.packetsOut.load());
        st.set_bytes_out(bytes);
        st.set_bitrate_kbps(double(bytes - prevBytes_) * 8.0 / 1000.0 / secs);
        st.set_video_fps(double(video - prevVideo_) / secs);
        st.set_media_time_ms(s_.mediaTimeMs.load());
        const int64_t since = s_.streamingSinceUnixMs.load();
        st.set_uptime_ms(since ? os::nowUnixMs() - since : 0);
        st.set_reconnects(s_.reconnects.load());

        prevTime_ = now;
        prevBytes_ = bytes;
        prevVideo_ = video;
        return st;
    }

private:
    const WorkerStatus& s_;
    os::SteadyTime prevTime_;
    uint64_t prevBytes_ = 0;
    uint64_t prevVideo_ = 0;
};

std::atomic<Pipeline*> g_pipeline{nullptr};

#ifdef _WIN32
BOOL WINAPI consoleHandler(DWORD) {
    if (auto* p = g_pipeline.load()) p->requestStop();
    return TRUE;
}
#else
void signalHandler(int) {
    if (auto* p = g_pipeline.load()) p->requestStop();
}
#endif

void installStopHandlers() {
#ifdef _WIN32
    SetConsoleCtrlHandler(consoleHandler, TRUE);
#else
    std::signal(SIGINT, signalHandler);
    std::signal(SIGTERM, signalHandler);
#endif
}

int runStandalone(const std::string& configFile) {
    std::ifstream in(os::platform::utf8ToPath(configFile), std::ios::binary);
    if (!in) {
        spdlog::error("cannot read {}", configFile);
        return kExitConfig;
    }
    std::stringstream buf;
    buf << in.rdbuf();
    v1::StreamConfig config;
    const auto st = google::protobuf::util::JsonStringToMessage(buf.str(), &config);
    if (!st.ok()) {
        spdlog::error("invalid config {}: {}", configFile, st.ToString());
        return kExitConfig;
    }

    installFfmpegLog(&logTo, AV_LOG_WARNING);
    WorkerStatus status;
    Pipeline pipeline(config, status,
                      {[](v1::StreamState s, const std::string& m) { spdlog::info("state {}: {}", os::stateName(s), m); },
                       &logTo});
    g_pipeline = &pipeline;
    installStopHandlers();

    StatsCalculator calc(status);
    Ticker stats(std::chrono::seconds(5), [&] {
        if (status.currentState() != v1::STREAM_STATE_STREAMING) return;
        const auto s = calc.next();
        spdlog::info("{} packets, {:.0f} kbit/s, {:.1f} fps, media time {:.1f} s", s.packets_out(),
                     s.bitrate_kbps(), s.video_fps(), s.media_time_ms() / 1000.0);
    });
    const int code = pipeline.run();
    g_pipeline = nullptr;
    return code;
}

std::string readEnv(const char* name) {
#ifdef _WIN32
    char* value = nullptr;
    size_t len = 0;
    if (_dupenv_s(&value, &len, name) != 0 || value == nullptr) return {};
    std::string result(value);
    free(value);
    return result;
#else
    const char* value = std::getenv(name);
    return value ? value : "";
#endif
}

int runManaged(const Args& args) {
    const std::string token = readEnv("OPENSTREAMER_TOKEN");
    if (token.empty()) {
        spdlog::error("OPENSTREAMER_TOKEN is not set");
        return kExitConfig;
    }

    ControlClient client(args.manager, args.workerId, token);
    auto start = client.connect(std::chrono::seconds(10));
    if (!start) return kExitManagerLost;
    spdlog::info("stream {} ({}) assigned by manager", start->config().stream_id(), start->config().name());

    auto sendLog = [&client](v1::LogLevel level, const std::string& msg) {
        logTo(level, msg);
        v1::WorkerEvent ev;
        ev.mutable_log()->set_level(level);
        ev.mutable_log()->set_message(msg);
        ev.mutable_log()->set_unix_ms(os::nowUnixMs());
        client.send(ev);
    };
    installFfmpegLog(sendLog, AV_LOG_WARNING);

    WorkerStatus status;
    Pipeline pipeline(start->config(), status,
                      {[&client](v1::StreamState s, const std::string& m) {
                           spdlog::info("state {}: {}", os::stateName(s), m);
                           v1::WorkerEvent ev;
                           ev.mutable_state()->set_state(s);
                           ev.mutable_state()->set_message(m);
                           client.send(ev);
                       },
                       sendLog});
    g_pipeline = &pipeline;
    installStopHandlers();

    std::atomic<bool> managerLost{false};
    client.startReader(
        [&pipeline](const v1::ManagerCommand& cmd) {
            if (cmd.has_stop()) {
                spdlog::info("stop requested by manager: {}", cmd.stop().reason());
                pipeline.requestStop();
            }
        },
        [&] {
            spdlog::error("lost the connection to the manager, stopping");
            managerLost = true;
            pipeline.requestStop();
        });

    // Heartbeats carry the pipeline's last-progress time so the manager can detect a hung
    // pipeline even though this thread is alive. Stats go out about once a second.
    const auto interval = std::chrono::milliseconds(start->heartbeat_interval_ms() ? start->heartbeat_interval_ms() : 1000);
    StatsCalculator calc(status);
    uint64_t seq = 0;
    auto lastStats = os::SteadyClock::now();
    Ticker heartbeat(interval, [&] {
        v1::WorkerEvent hb;
        auto* h = hb.mutable_heartbeat();
        h->set_seq(++seq);
        h->set_sent_unix_ms(os::nowUnixMs());
        h->set_state(status.currentState());
        h->set_last_progress_unix_ms(status.lastProgressUnixMs.load());
        h->set_packets_out(status.packetsOut.load());
        h->set_bytes_out(status.bytesOut.load());
        client.send(hb);

        const auto now = os::SteadyClock::now();
        if (now - lastStats >= std::chrono::milliseconds(950)) {
            lastStats = now;
            v1::WorkerEvent ev;
            *ev.mutable_stats()->mutable_stats() = calc.next();
            client.send(ev);
        }
    });

    int code = pipeline.run();
    heartbeat.stop();
    g_pipeline = nullptr;
    if (managerLost) code = kExitManagerLost;
    client.close();
    spdlog::info("exiting with code {}", code);
    return code;
}

int realMain(const std::vector<std::string>& argv) {
    Args args;
    if (!parseArgs(argv, args)) {
        printUsage();
        return kExitConfig;
    }
    os::initLogging("worker", spdlog::level::from_str(args.logLevel));
    avformat_network_init();
    const int code = args.configFile.empty() ? runManaged(args) : runStandalone(args.configFile);
    avformat_network_deinit();
    spdlog::shutdown();
    return code;
}

}  // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    std::vector<std::string> args;
    for (int i = 0; i < argc; ++i) args.push_back(os::platform::wideToUtf8(argv[i]));
    return realMain(args);
}
#else
int main(int argc, char** argv) { return realMain(std::vector<std::string>(argv, argv + argc)); }
#endif
