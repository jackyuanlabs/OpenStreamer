#include "Supervisor.h"

#include <algorithm>
#include <cstdio>
#include <set>
#include <thread>

#include <google/protobuf/util/message_differencer.h>
#include <spdlog/spdlog.h>

#include "MediaPath.h"

namespace openstreamer::manager {

namespace {

constexpr int kExitConfig = 1;  // worker ExitCode::kExitConfig

std::string seconds(milliseconds ms) {
    const auto s = ms.count() / 1000.0;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f s", s);
    return buf;
}

}  // namespace

Supervisor::Supervisor(SupervisorOptions options, ProcessLauncher& launcher, EventSink& sink, Clock clock)
    : options_(std::move(options)), launcher_(launcher), sink_(sink), clock_(std::move(clock)) {}

Supervisor::~Supervisor() = default;

// ---------------------------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------------------------

void Supervisor::startStream(const v1::StreamConfig& config) {
    Outbox out;
    {
        std::lock_guard lock(mutex_);
        startLocked(config, out);
    }
    deliver(out);
}

void Supervisor::stopStream(const std::string& streamId, const std::string& reason) {
    Outbox out;
    {
        std::lock_guard lock(mutex_);
        stopLocked(streamId, reason, true, out);
    }
    deliver(out);
}

void Supervisor::reconcile(const std::vector<v1::StreamConfig>& desired) {
    Outbox out;
    {
        std::lock_guard lock(mutex_);
        std::set<std::string> wanted;
        for (const auto& c : desired) wanted.insert(c.stream_id());
        std::vector<std::string> extra;
        for (const auto& [id, e] : entries_) {
            if (e.desiredRunning && !wanted.contains(id)) extra.push_back(id);
        }
        for (const auto& id : extra) stopLocked(id, "not desired by the API Service", true, out);
        for (const auto& c : desired) startLocked(c, out);
    }
    deliver(out);
}

void Supervisor::startLocked(const v1::StreamConfig& config, Outbox& out) {
    const std::string& id = config.stream_id();
    if (id.empty()) {
        spdlog::warn("ignoring start command without stream id");
        return;
    }

    auto it = entries_.find(id);
    if (it != entries_.end()) {
        Entry& e = it->second;
        if (e.desiredRunning && google::protobuf::util::MessageDifferencer::Equals(e.config, config)) {
            out.events.emplace_back();
            *out.events.back().mutable_status() = statusOf(id, e);  // already running: re-report
            return;
        }
        e.config = config;
        std::string error;
        if (!resolveConfig(e, error)) {
            e.desiredRunning = false;
            setState(id, e, v1::STREAM_STATE_FAILED, error, out);
            if (e.process) killWorker(id, e, error, out);
            return;
        }
        e.desiredRunning = true;
        e.restarts = 0;
        e.recentRestarts.clear();
        if (e.process) {
            // Running with an older config (or still stopping): restart once it has exited.
            e.restartOnExit = true;
            if (!e.stopRequestedAt) {
                e.stopRequestedAt = clock_();
                if (e.link) {
                    v1::ManagerCommand cmd;
                    cmd.mutable_stop()->set_reason("configuration changed");
                    out.commands.emplace_back(e.link, cmd);
                }
            }
            setState(id, e, v1::STREAM_STATE_RESTARTING, "applying new configuration", out);
        } else {
            e.respawnAt.reset();
            spawn(id, e, out);
        }
        return;
    }

    size_t running = 0;
    for (const auto& [_, e] : entries_) running += e.desiredRunning ? 1 : 0;

    Entry& e = entries_[id];
    e.config = config;
    std::string error;
    if (running >= options_.maxStreams) {
        error = "node is at capacity (" + std::to_string(options_.maxStreams) + " streams)";
    } else if (!resolveConfig(e, error)) {
        // error already set
    } else {
        e.desiredRunning = true;
        spawn(id, e, out);
        return;
    }
    setState(id, e, v1::STREAM_STATE_FAILED, error, out);
    entries_.erase(id);
}

void Supervisor::stopLocked(const std::string& streamId, const std::string& reason, bool report, Outbox& out) {
    auto it = entries_.find(streamId);
    if (it == entries_.end()) {
        if (report) {
            out.events.emplace_back();
            auto* st = out.events.back().mutable_status();
            st->set_stream_id(streamId);
            st->set_state(v1::STREAM_STATE_STOPPED);
            st->set_message("not running");
        }
        return;
    }
    Entry& e = it->second;
    e.desiredRunning = false;
    e.restartOnExit = false;
    e.respawnAt.reset();

    if (!e.process) {
        if (report) setState(streamId, e, v1::STREAM_STATE_STOPPED, "stopped", out);
        entries_.erase(it);
        return;
    }
    if (!e.stopRequestedAt) {
        e.stopRequestedAt = clock_();
        if (e.link) {
            v1::ManagerCommand cmd;
            cmd.mutable_stop()->set_reason(reason);
            out.commands.emplace_back(e.link, cmd);
        } else {
            // Not connected yet: nothing to flush, a hard kill is fine.
            killWorker(streamId, e, "stopped before the worker connected", out);
        }
    }
    if (report) setState(streamId, e, v1::STREAM_STATE_STOPPING, "stopping: " + reason, out);
}

bool Supervisor::resolveConfig(Entry& e, std::string& error) {
    e.workerConfig = e.config;
    const auto& in = e.config.input();
    if (in.kind() != v1::InputConfig::KIND_FILE) return true;
    try {
        const auto path = resolveMediaPath(options_.mediaRoot, in.media_scope(), in.path());
        auto* win = e.workerConfig.mutable_input();
        win->set_path(platform::pathToUtf8(path));
        win->clear_media_scope();
        return true;
    } catch (const std::exception& ex) {
        error = ex.what();
        return false;
    }
}

// ---------------------------------------------------------------------------------------------
// Process lifecycle
// ---------------------------------------------------------------------------------------------

void Supervisor::spawn(const std::string& streamId, Entry& e, Outbox& out) {
    e.workerId = newUuid();
    e.token = randomHex(32);
    e.tokenUsed = false;
    e.link.reset();
    e.stopRequestedAt.reset();
    e.killReason.clear();
    e.workerState = v1::STREAM_STATE_STARTING;
    e.lastProgressUnixMs = 0;
    e.spawnedAt = clock_();

    try {
        e.process = launcher_.launch({streamId, e.workerId, e.token});
    } catch (const std::exception& ex) {
        e.process.reset();
        bool erase = false;
        scheduleRestart(streamId, e, std::string("cannot start worker: ") + ex.what(), out, erase);
        if (erase) entries_.erase(streamId);  // note: e is dangling after this
        return;
    }
    workerToStream_[e.workerId] = streamId;
    spdlog::info("stream {}: worker {} started (pid {})", streamId, e.workerId, e.process->pid());
    setState(streamId, e, v1::STREAM_STATE_STARTING, "worker started", out);
}

void Supervisor::killWorker(const std::string& streamId, Entry& e, const std::string& reason, Outbox& out) {
    if (!e.process) return;
    spdlog::warn("stream {}: killing worker pid {}: {}", streamId, e.process->pid(), reason);
    e.killReason = reason;
    e.process->kill();
    if (e.link) out.cancels.push_back(e.link);
}

void Supervisor::releaseWorker(Entry& e, Outbox& out) {
    if (e.link) out.cancels.push_back(e.link);
    workerToStream_.erase(e.workerId);
    e.link.reset();
    e.process.reset();
    e.workerId.clear();
    e.token.clear();
    e.stopRequestedAt.reset();
}

void Supervisor::handleExit(const std::string& streamId, Entry& e, Outbox& out, bool& erase) {
    const int code = e.process->exitCode().value_or(-1);
    const std::string killReason = e.killReason;
    const v1::StreamState workerState = e.workerState;
    spdlog::info("stream {}: worker pid {} exited with code {}", streamId, e.process->pid(), code);
    releaseWorker(e, out);

    if (e.restartOnExit && e.desiredRunning) {
        e.restartOnExit = false;
        spawn(streamId, e, out);
        return;
    }
    if (!e.desiredRunning) {
        setState(streamId, e, v1::STREAM_STATE_STOPPED, "stopped", out);
        erase = true;
        return;
    }
    if (killReason.empty() && code == 0 && workerState == v1::STREAM_STATE_STOPPED) {
        // End of input: the stream completed normally.
        e.desiredRunning = false;
        setState(streamId, e, v1::STREAM_STATE_STOPPED, e.message.empty() ? "finished" : e.message, out);
        erase = true;
        return;
    }
    if (killReason.empty() && code == kExitConfig) {
        e.desiredRunning = false;
        setState(streamId, e, v1::STREAM_STATE_FAILED, e.message.empty() ? "invalid configuration" : e.message, out);
        erase = true;
        return;
    }
    std::string reason = killReason;
    if (reason.empty()) {
        reason = "worker exited with code " + std::to_string(code);
        if (workerState == v1::STREAM_STATE_FAILED && !e.message.empty()) reason += ": " + e.message;
    }
    scheduleRestart(streamId, e, reason, out, erase);
}

void Supervisor::scheduleRestart(const std::string& streamId, Entry& e, const std::string& reason, Outbox& out,
                                 bool& erase) {
    const SteadyTime now = clock_();
    while (!e.recentRestarts.empty() && now - e.recentRestarts.front() > options_.restartWindow) {
        e.recentRestarts.pop_front();
    }
    if (static_cast<int>(e.recentRestarts.size()) >= options_.maxRestarts) {
        e.desiredRunning = false;
        setState(streamId, e, v1::STREAM_STATE_FAILED,
                 "giving up after " + std::to_string(e.recentRestarts.size()) + " restarts within " +
                     seconds(options_.restartWindow) + "; last error: " + reason,
                 out);
        erase = true;
        return;
    }
    auto backoff = options_.initialBackoff * (1LL << std::min<size_t>(e.recentRestarts.size(), 20));
    backoff = std::min<milliseconds>(backoff, options_.maxBackoff);
    e.recentRestarts.push_back(now);
    e.restarts++;
    e.respawnAt = now + backoff;
    setState(streamId, e, v1::STREAM_STATE_RESTARTING, reason + "; restarting in " + seconds(backoff), out);
}

// ---------------------------------------------------------------------------------------------
// Worker protocol
// ---------------------------------------------------------------------------------------------

std::optional<v1::WorkerStart> Supervisor::attachWorker(const v1::WorkerHello& hello, std::shared_ptr<WorkerLink> link) {
    std::lock_guard lock(mutex_);
    auto w = workerToStream_.find(hello.worker_id());
    if (w == workerToStream_.end()) {
        spdlog::warn("rejecting unknown worker id {}", hello.worker_id());
        return std::nullopt;
    }
    Entry& e = entries_.at(w->second);
    if (e.tokenUsed || !constantTimeEquals(e.token, hello.token()) || !e.process ||
        e.process->pid() != hello.pid()) {
        spdlog::warn("rejecting worker {}: bad token, reused token or pid mismatch", hello.worker_id());
        return std::nullopt;
    }
    e.tokenUsed = true;
    e.link = std::move(link);
    e.lastHeartbeat = clock_();
    spdlog::info("stream {}: worker {} connected (version {})", w->second, hello.worker_id(), hello.version());

    v1::WorkerStart start;
    *start.mutable_config() = e.workerConfig;
    start.set_heartbeat_interval_ms(static_cast<uint32_t>(options_.heartbeatInterval.count()));
    return start;
}

void Supervisor::onWorkerEvent(const std::string& workerId, const v1::WorkerEvent& event) {
    Outbox out;
    {
        std::lock_guard lock(mutex_);
        auto w = workerToStream_.find(workerId);
        if (w == workerToStream_.end()) return;  // stale worker
        const std::string streamId = w->second;
        Entry& e = entries_.at(streamId);
        const SteadyTime now = clock_();

        switch (event.event_case()) {
            case v1::WorkerEvent::kHeartbeat: {
                const auto& hb = event.heartbeat();
                e.lastHeartbeat = now;
                if (hb.last_progress_unix_ms() != e.lastProgressUnixMs) {
                    e.lastProgressUnixMs = hb.last_progress_unix_ms();
                    e.lastProgressAt = now;
                }
                break;
            }
            case v1::WorkerEvent::kState: {
                const auto& st = event.state();
                e.lastHeartbeat = now;
                e.workerState = st.state();
                if (st.state() == v1::STREAM_STATE_STREAMING) e.lastProgressAt = now;
                // While the manager is stopping/restarting the stream, keep that state visible.
                const bool managerOwnsState = e.stopRequestedAt.has_value();
                if (!managerOwnsState || st.state() == v1::STREAM_STATE_STOPPED) {
                    setState(streamId, e, st.state(), st.message(), out);
                } else {
                    e.message = st.message();
                }
                break;
            }
            case v1::WorkerEvent::kStats: {
                out.events.emplace_back();
                auto* s = out.events.back().mutable_stats();
                s->set_stream_id(streamId);
                *s->mutable_stats() = event.stats().stats();
                break;
            }
            case v1::WorkerEvent::kLog: {
                out.events.emplace_back();
                auto* l = out.events.back().mutable_log();
                l->set_stream_id(streamId);
                l->set_level(event.log().level());
                l->set_message(event.log().message());
                l->set_unix_ms(event.log().unix_ms());
                break;
            }
            default:
                break;
        }
    }
    deliver(out);
}

void Supervisor::detachWorker(const std::string& workerId, const WorkerLink* link) {
    std::lock_guard lock(mutex_);
    auto w = workerToStream_.find(workerId);
    if (w == workerToStream_.end()) return;
    Entry& e = entries_.at(w->second);
    if (e.link.get() == link) e.link.reset();
    // The process is reaped in tick(); a worker that lost its connection exits by itself, and
    // the heartbeat TTL catches one that does not.
}

// ---------------------------------------------------------------------------------------------
// Watchdogs
// ---------------------------------------------------------------------------------------------

void Supervisor::tick() {
    Outbox out;
    {
        std::lock_guard lock(mutex_);
        const SteadyTime now = clock_();
        std::vector<std::string> ids;
        for (const auto& [id, _] : entries_) ids.push_back(id);

        for (const auto& id : ids) {
            auto it = entries_.find(id);
            if (it == entries_.end()) continue;
            Entry& e = it->second;
            bool erase = false;

            if (e.process && e.process->hasExited()) {
                handleExit(id, e, out, erase);
            } else if (e.process) {
                if (e.stopRequestedAt) {
                    if (now - *e.stopRequestedAt > options_.stopTimeout && e.killReason.empty()) {
                        killWorker(id, e, "did not stop within " + seconds(options_.stopTimeout), out);
                    }
                } else if (e.killReason.empty()) {
                    if (!e.tokenUsed) {
                        if (now - e.spawnedAt > options_.registrationTimeout) {
                            killWorker(id, e, "worker did not connect within " + seconds(options_.registrationTimeout), out);
                        }
                    } else if (now - e.lastHeartbeat > options_.heartbeatTtl) {
                        killWorker(id, e, "no heartbeat for " + seconds(options_.heartbeatTtl), out);
                    } else if (e.workerState == v1::STREAM_STATE_STREAMING &&
                               now - e.lastProgressAt > options_.stallTimeout) {
                        killWorker(id, e, "no progress for " + seconds(options_.stallTimeout), out);
                    }
                }
            } else if (e.respawnAt && now >= *e.respawnAt) {
                e.respawnAt.reset();
                spawn(id, e, out);
                if (!entries_.contains(id)) continue;
            }
            if (erase) entries_.erase(id);
        }
    }
    deliver(out);
}

void Supervisor::shutdown(milliseconds timeout) {
    {
        Outbox out;
        {
            std::lock_guard lock(mutex_);
            reporting_ = false;
            std::vector<std::string> ids;
            for (const auto& [id, _] : entries_) ids.push_back(id);
            for (const auto& id : ids) stopLocked(id, "manager shutting down", false, out);
        }
        deliver(out);
    }
    const auto deadline = SteadyClock::now() + timeout;
    while (SteadyClock::now() < deadline) {
        tick();
        if (streamCount() == 0) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    std::lock_guard lock(mutex_);
    for (auto& [id, e] : entries_) {
        if (e.process) {
            spdlog::warn("stream {}: killing worker pid {} at shutdown", id, e.process->pid());
            e.process->kill();
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Reporting
// ---------------------------------------------------------------------------------------------

void Supervisor::setState(const std::string& streamId, Entry& e, v1::StreamState state, const std::string& message,
                          Outbox& out) {
    e.state = state;
    e.message = message;
    if (state == v1::STREAM_STATE_FAILED || state == v1::STREAM_STATE_RESTARTING) {
        spdlog::warn("stream {}: {}: {}", streamId, stateName(state), message);
    } else {
        spdlog::info("stream {}: {}: {}", streamId, stateName(state), message);
    }
    out.events.emplace_back();
    *out.events.back().mutable_status() = statusOf(streamId, e);
}

v1::NodeStreamStatus Supervisor::statusOf(const std::string& streamId, const Entry& e) const {
    v1::NodeStreamStatus st;
    st.set_stream_id(streamId);
    st.set_state(e.state);
    st.set_message(e.message);
    st.set_restarts(e.restarts);
    st.set_pid(e.process ? e.process->pid() : 0);
    return st;
}

void Supervisor::deliver(Outbox& out) {
    for (auto& [link, cmd] : out.commands) link->send(cmd);
    for (auto& link : out.cancels) link->cancel();
    bool reporting;
    {
        std::lock_guard lock(mutex_);
        reporting = reporting_;
    }
    if (!reporting) return;
    for (const auto& ev : out.events) sink_.publish(ev);
}

std::vector<v1::NodeStreamStatus> Supervisor::snapshot() {
    std::lock_guard lock(mutex_);
    std::vector<v1::NodeStreamStatus> list;
    for (const auto& [id, e] : entries_) list.push_back(statusOf(id, e));
    return list;
}

size_t Supervisor::streamCount() {
    std::lock_guard lock(mutex_);
    return entries_.size();
}

}  // namespace openstreamer::manager
