#pragma once
// Supervises the worker processes of one node: spawning, the worker handshake, heartbeats and
// TTL / stall watchdogs, restarts with exponential backoff and a crash-loop guard.
//
// Threading: all public methods are thread-safe. Outgoing messages (to the API Service and to
// workers) are collected while the lock is held and delivered after it is released, so a slow
// network peer can never block supervision.

#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "openstreamer/Platform.h"
#include "openstreamer/Util.h"
#include "openstreamer/v1/node.pb.h"
#include "openstreamer/v1/worker.pb.h"

namespace openstreamer::manager {

using std::chrono::milliseconds;

struct SupervisorOptions {
    milliseconds heartbeatInterval{1000};     // told to workers
    milliseconds heartbeatTtl{5000};          // no heartbeat for this long -> hung
    milliseconds registrationTimeout{10000};  // no hello after spawn -> hung
    milliseconds stallTimeout{10000};         // STREAMING without progress -> hung
    milliseconds stopTimeout{5000};           // graceful stop -> hard kill
    milliseconds initialBackoff{1000};
    milliseconds maxBackoff{30000};
    int maxRestarts = 5;                      // within restartWindow, then FAILED
    milliseconds restartWindow{120000};
    size_t maxStreams = 16;
    std::filesystem::path mediaRoot;
};

struct LaunchRequest {
    std::string streamId;
    std::string workerId;
    std::string token;
};

// Starts worker processes (real: OpenStreamer.exe; tests: fakes).
class ProcessLauncher {
public:
    virtual ~ProcessLauncher() = default;
    virtual std::unique_ptr<platform::ChildProcess> launch(const LaunchRequest& request) = 0;
};

// The manager's end of one worker's control stream.
class WorkerLink {
public:
    virtual ~WorkerLink() = default;
    virtual bool send(const v1::ManagerCommand& command) = 0;
    virtual void cancel() = 0;  // abort the stream
};

// Receives status/stats/log events destined for the API Service.
class EventSink {
public:
    virtual ~EventSink() = default;
    virtual void publish(const v1::NodeEvent& event) = 0;
};

class Supervisor {
public:
    using Clock = std::function<SteadyTime()>;

    Supervisor(SupervisorOptions options, ProcessLauncher& launcher, EventSink& sink,
               Clock clock = [] { return SteadyClock::now(); });
    ~Supervisor();

    // --- Commands from the API Service --------------------------------------------------------
    void startStream(const v1::StreamConfig& config);
    void stopStream(const std::string& streamId, const std::string& reason);
    // Starts every desired stream that is not running and stops every running stream that is
    // not desired.
    void reconcile(const std::vector<v1::StreamConfig>& desired);

    // --- Worker protocol ------------------------------------------------------------------------
    // Validates a worker's hello (worker id, single-use token, pid). Returns the start command
    // to send, or std::nullopt to reject the connection.
    std::optional<v1::WorkerStart> attachWorker(const v1::WorkerHello& hello, std::shared_ptr<WorkerLink> link);
    void onWorkerEvent(const std::string& workerId, const v1::WorkerEvent& event);
    void detachWorker(const std::string& workerId, const WorkerLink* link);

    // --- Housekeeping ---------------------------------------------------------------------------
    // Runs watchdogs, reaps exited processes and performs scheduled restarts. Call periodically.
    void tick();
    // Graceful stop of everything (shutdown). Does not report to the API Service.
    void shutdown(milliseconds timeout);

    std::vector<v1::NodeStreamStatus> snapshot();
    size_t streamCount();

private:
    struct Entry {
        v1::StreamConfig config;        // as received (relative media path)
        v1::StreamConfig workerConfig;  // with the input path resolved on this node
        bool desiredRunning = false;
        bool restartOnExit = false;     // config changed while running
        v1::StreamState state = v1::STREAM_STATE_UNSPECIFIED;
        std::string message;
        uint32_t restarts = 0;
        std::deque<SteadyTime> recentRestarts;
        std::optional<SteadyTime> respawnAt;

        // Current worker process.
        std::string workerId;
        std::string token;
        bool tokenUsed = false;
        std::unique_ptr<platform::ChildProcess> process;
        std::shared_ptr<WorkerLink> link;
        SteadyTime spawnedAt{};
        SteadyTime lastHeartbeat{};
        SteadyTime lastProgressAt{};
        int64_t lastProgressUnixMs = 0;
        v1::StreamState workerState = v1::STREAM_STATE_UNSPECIFIED;
        std::optional<SteadyTime> stopRequestedAt;
        std::string killReason;         // set when the watchdog killed the worker
    };

    struct Outbox {
        std::vector<v1::NodeEvent> events;
        std::vector<std::pair<std::shared_ptr<WorkerLink>, v1::ManagerCommand>> commands;
        std::vector<std::shared_ptr<WorkerLink>> cancels;
    };

    void startLocked(const v1::StreamConfig& config, Outbox& out);
    void stopLocked(const std::string& streamId, const std::string& reason, bool report, Outbox& out);
    bool resolveConfig(Entry& e, std::string& error);
    void spawn(const std::string& streamId, Entry& e, Outbox& out);
    void killWorker(const std::string& streamId, Entry& e, const std::string& reason, Outbox& out);
    void handleExit(const std::string& streamId, Entry& e, Outbox& out, bool& erase);
    void scheduleRestart(const std::string& streamId, Entry& e, const std::string& reason, Outbox& out, bool& erase);
    void releaseWorker(Entry& e, Outbox& out);
    void setState(const std::string& streamId, Entry& e, v1::StreamState state, const std::string& message, Outbox& out);
    v1::NodeStreamStatus statusOf(const std::string& streamId, const Entry& e) const;
    void deliver(Outbox& out);

    SupervisorOptions options_;
    ProcessLauncher& launcher_;
    EventSink& sink_;
    Clock clock_;

    std::mutex mutex_;
    std::map<std::string, Entry> entries_;               // by stream id
    std::map<std::string, std::string> workerToStream_;  // worker id -> stream id
    bool reporting_ = true;                              // false during shutdown
};

}  // namespace openstreamer::manager
