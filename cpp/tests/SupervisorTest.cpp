// Supervisor behaviour with fake processes, fake worker links and a manual clock.
#include <gtest/gtest.h>

#include "Supervisor.h"

using namespace openstreamer;
using namespace openstreamer::manager;
using std::chrono::milliseconds;

namespace {

struct ProcState {
    uint32_t pid = 0;
    bool exited = false;
    int code = 0;
    bool killed = false;
};

class FakeProcess final : public platform::ChildProcess {
public:
    explicit FakeProcess(std::shared_ptr<ProcState> s) : s_(std::move(s)) {}
    uint32_t pid() const override { return s_->pid; }
    bool hasExited() override { return s_->exited; }
    std::optional<int> exitCode() override { return s_->exited ? std::optional<int>(s_->code) : std::nullopt; }
    void kill() override {
        s_->killed = true;
        s_->exited = true;
        s_->code = 137;
    }
    bool waitFor(milliseconds) override { return s_->exited; }

private:
    std::shared_ptr<ProcState> s_;
};

class FakeLauncher final : public ProcessLauncher {
public:
    std::unique_ptr<platform::ChildProcess> launch(const LaunchRequest& r) override {
        requests.push_back(r);
        auto s = std::make_shared<ProcState>();
        s->pid = 1000 + static_cast<uint32_t>(requests.size());
        procs.push_back(s);
        return std::make_unique<FakeProcess>(s);
    }
    std::vector<LaunchRequest> requests;
    std::vector<std::shared_ptr<ProcState>> procs;
};

class FakeLink final : public WorkerLink {
public:
    bool send(const v1::ManagerCommand& c) override {
        commands.push_back(c);
        return true;
    }
    void cancel() override { cancelled = true; }
    std::vector<v1::ManagerCommand> commands;
    bool cancelled = false;
};

class RecordingSink final : public EventSink {
public:
    void publish(const v1::NodeEvent& e) override { events.push_back(e); }
    std::vector<v1::NodeEvent> events;
    v1::NodeStreamStatus last(const std::string& id) const {
        for (auto it = events.rbegin(); it != events.rend(); ++it) {
            if (it->has_status() && it->status().stream_id() == id) return it->status();
        }
        return {};
    }
};

class SupervisorTest : public ::testing::Test {
protected:
    SupervisorTest() {
        opts_.heartbeatInterval = milliseconds(100);
        opts_.heartbeatTtl = milliseconds(500);
        opts_.registrationTimeout = milliseconds(1000);
        opts_.stallTimeout = milliseconds(2000);
        opts_.stopTimeout = milliseconds(1000);
        opts_.initialBackoff = milliseconds(100);
        opts_.maxBackoff = milliseconds(800);
        opts_.maxRestarts = 3;
        opts_.restartWindow = milliseconds(60000);
        sup_ = std::make_unique<Supervisor>(opts_, launcher_, sink_, [this] { return now_; });
    }

    static v1::StreamConfig config(const std::string& id) {
        v1::StreamConfig c;
        c.set_stream_id(id);
        c.set_name("test " + id);
        c.mutable_input()->set_kind(v1::InputConfig::KIND_URL);
        c.mutable_input()->set_url("srt://127.0.0.1:7000");
        c.mutable_output()->set_protocol(v1::OutputConfig::PROTOCOL_SRT);
        c.mutable_output()->set_url("srt://127.0.0.1:9000");
        return c;
    }

    void advance(milliseconds d) {
        now_ += d;
        sup_->tick();
    }

    // Connects the most recently launched worker with valid credentials.
    std::shared_ptr<FakeLink> connectLatest() {
        const auto& r = launcher_.requests.back();
        v1::WorkerHello hello;
        hello.set_worker_id(r.workerId);
        hello.set_token(r.token);
        hello.set_pid(launcher_.procs.back()->pid);
        auto link = std::make_shared<FakeLink>();
        EXPECT_TRUE(sup_->attachWorker(hello, link).has_value());
        return link;
    }

    void workerState(v1::StreamState s, const std::string& msg = {}) {
        v1::WorkerEvent ev;
        ev.mutable_state()->set_state(s);
        ev.mutable_state()->set_message(msg);
        sup_->onWorkerEvent(launcher_.requests.back().workerId, ev);
    }

    void heartbeat(int64_t lastProgress) {
        v1::WorkerEvent ev;
        ev.mutable_heartbeat()->set_state(v1::STREAM_STATE_STREAMING);
        ev.mutable_heartbeat()->set_last_progress_unix_ms(lastProgress);
        sup_->onWorkerEvent(launcher_.requests.back().workerId, ev);
    }

    SupervisorOptions opts_;
    FakeLauncher launcher_;
    RecordingSink sink_;
    SteadyTime now_ = SteadyClock::now();
    std::unique_ptr<Supervisor> sup_;
};

}  // namespace

TEST_F(SupervisorTest, HandsConfigToWorkerAfterValidHello) {
    sup_->startStream(config("s1"));
    ASSERT_EQ(launcher_.requests.size(), 1u);
    EXPECT_EQ(sink_.last("s1").state(), v1::STREAM_STATE_STARTING);

    const auto& r = launcher_.requests[0];
    v1::WorkerHello hello;
    hello.set_worker_id(r.workerId);
    hello.set_token(r.token);
    hello.set_pid(launcher_.procs[0]->pid);
    auto start = sup_->attachWorker(hello, std::make_shared<FakeLink>());
    ASSERT_TRUE(start.has_value());
    EXPECT_EQ(start->config().stream_id(), "s1");
    EXPECT_EQ(start->heartbeat_interval_ms(), 100u);
}

TEST_F(SupervisorTest, RejectsBadTokenUnknownWorkerAndTokenReuse) {
    sup_->startStream(config("s1"));
    const auto& r = launcher_.requests[0];
    v1::WorkerHello hello;
    hello.set_worker_id(r.workerId);
    hello.set_pid(launcher_.procs[0]->pid);

    hello.set_token("wrong");
    EXPECT_FALSE(sup_->attachWorker(hello, std::make_shared<FakeLink>()));

    hello.set_token(r.token);
    hello.set_pid(4242);  // pid mismatch
    EXPECT_FALSE(sup_->attachWorker(hello, std::make_shared<FakeLink>()));

    hello.set_pid(launcher_.procs[0]->pid);
    EXPECT_TRUE(sup_->attachWorker(hello, std::make_shared<FakeLink>()));
    EXPECT_FALSE(sup_->attachWorker(hello, std::make_shared<FakeLink>())) << "token is single use";

    hello.set_worker_id("not-a-worker");
    EXPECT_FALSE(sup_->attachWorker(hello, std::make_shared<FakeLink>()));
}

TEST_F(SupervisorTest, RegistrationTimeoutKillsAndRestarts) {
    sup_->startStream(config("s1"));
    advance(milliseconds(900));
    EXPECT_FALSE(launcher_.procs[0]->killed);
    advance(milliseconds(200));
    EXPECT_TRUE(launcher_.procs[0]->killed);

    advance(milliseconds(10));  // reap
    EXPECT_EQ(sink_.last("s1").state(), v1::STREAM_STATE_RESTARTING);
    EXPECT_NE(sink_.last("s1").message().find("did not connect"), std::string::npos);
    EXPECT_EQ(launcher_.requests.size(), 1u);
    advance(milliseconds(150));  // initial backoff 100 ms
    EXPECT_EQ(launcher_.requests.size(), 2u);
    EXPECT_EQ(sink_.last("s1").restarts(), 1u);
}

TEST_F(SupervisorTest, MissingHeartbeatsKillHungWorker) {
    sup_->startStream(config("s1"));
    auto link = connectLatest();
    workerState(v1::STREAM_STATE_STREAMING);
    for (int i = 0; i < 10; ++i) {
        advance(milliseconds(100));
        heartbeat(1000 + i);
    }
    EXPECT_FALSE(launcher_.procs[0]->killed);

    advance(milliseconds(600));  // > 500 ms TTL without heartbeat
    EXPECT_TRUE(launcher_.procs[0]->killed);
    EXPECT_TRUE(link->cancelled);
    advance(milliseconds(10));
    EXPECT_EQ(sink_.last("s1").state(), v1::STREAM_STATE_RESTARTING);
    EXPECT_NE(sink_.last("s1").message().find("no heartbeat"), std::string::npos);
    advance(milliseconds(150));
    EXPECT_EQ(launcher_.requests.size(), 2u) << "replacement worker started";
}

TEST_F(SupervisorTest, StalledPipelineIsKilledEvenWithHeartbeats) {
    sup_->startStream(config("s1"));
    connectLatest();
    workerState(v1::STREAM_STATE_STREAMING);
    for (int i = 0; i < 30 && !launcher_.procs[0]->killed; ++i) {  // heartbeats, progress frozen
        advance(milliseconds(100));
        heartbeat(1000);
    }
    EXPECT_TRUE(launcher_.procs[0]->killed);
    advance(milliseconds(10));
    EXPECT_NE(sink_.last("s1").message().find("no progress"), std::string::npos);
}

TEST_F(SupervisorTest, NoStallCheckWhileWaitingForPeer) {
    sup_->startStream(config("s1"));
    connectLatest();
    workerState(v1::STREAM_STATE_WAITING_PEER);
    for (int i = 0; i < 50; ++i) {
        advance(milliseconds(100));
        v1::WorkerEvent ev;
        ev.mutable_heartbeat()->set_state(v1::STREAM_STATE_WAITING_PEER);
        sup_->onWorkerEvent(launcher_.requests.back().workerId, ev);
    }
    EXPECT_FALSE(launcher_.procs[0]->killed);
}

TEST_F(SupervisorTest, CrashLoopGivesUp) {
    sup_->startStream(config("s1"));
    for (int i = 0; i < 10 && sink_.last("s1").state() != v1::STREAM_STATE_FAILED; ++i) {
        connectLatest();
        launcher_.procs.back()->exited = true;
        launcher_.procs.back()->code = 3;
        advance(milliseconds(10));
        advance(milliseconds(1000));  // past any backoff
    }
    EXPECT_EQ(sink_.last("s1").state(), v1::STREAM_STATE_FAILED);
    EXPECT_NE(sink_.last("s1").message().find("giving up"), std::string::npos);
    EXPECT_EQ(launcher_.requests.size(), 4u) << "1 start + 3 restarts";
    EXPECT_EQ(sup_->streamCount(), 0u);
}

TEST_F(SupervisorTest, StopIsGracefulAndDoesNotRestart) {
    sup_->startStream(config("s1"));
    auto link = connectLatest();
    workerState(v1::STREAM_STATE_STREAMING);

    sup_->stopStream("s1", "user request");
    ASSERT_EQ(link->commands.size(), 1u);
    EXPECT_TRUE(link->commands[0].has_stop());
    EXPECT_EQ(sink_.last("s1").state(), v1::STREAM_STATE_STOPPING);

    workerState(v1::STREAM_STATE_STOPPED, "stopped on request");
    launcher_.procs[0]->exited = true;
    advance(milliseconds(10));
    EXPECT_EQ(sink_.last("s1").state(), v1::STREAM_STATE_STOPPED);
    advance(milliseconds(5000));
    EXPECT_EQ(launcher_.requests.size(), 1u);
    EXPECT_EQ(sup_->streamCount(), 0u);
}

TEST_F(SupervisorTest, StopTimeoutKillsWorker) {
    sup_->startStream(config("s1"));
    connectLatest();
    sup_->stopStream("s1", "user request");
    advance(milliseconds(900));
    EXPECT_FALSE(launcher_.procs[0]->killed);
    advance(milliseconds(200));
    EXPECT_TRUE(launcher_.procs[0]->killed);
    advance(milliseconds(10));
    EXPECT_EQ(sink_.last("s1").state(), v1::STREAM_STATE_STOPPED);
    EXPECT_EQ(launcher_.requests.size(), 1u);
}

TEST_F(SupervisorTest, EndOfInputCompletesWithoutRestart) {
    sup_->startStream(config("s1"));
    connectLatest();
    workerState(v1::STREAM_STATE_STREAMING);
    workerState(v1::STREAM_STATE_STOPPED, "end of input");
    launcher_.procs[0]->exited = true;
    launcher_.procs[0]->code = 0;
    advance(milliseconds(10));
    EXPECT_EQ(sink_.last("s1").state(), v1::STREAM_STATE_STOPPED);
    EXPECT_EQ(sink_.last("s1").message(), "end of input");
    advance(milliseconds(5000));
    EXPECT_EQ(launcher_.requests.size(), 1u);
}

TEST_F(SupervisorTest, ConfigErrorFailsWithoutRestart) {
    sup_->startStream(config("s1"));
    connectLatest();
    workerState(v1::STREAM_STATE_FAILED, "invalid configuration: bad");
    launcher_.procs[0]->exited = true;
    launcher_.procs[0]->code = 1;
    advance(milliseconds(10));
    EXPECT_EQ(sink_.last("s1").state(), v1::STREAM_STATE_FAILED);
    advance(milliseconds(5000));
    EXPECT_EQ(launcher_.requests.size(), 1u);
}

TEST_F(SupervisorTest, ReconcileStartsMissingAndStopsUndesired) {
    sup_->startStream(config("a"));
    auto linkA = connectLatest();
    sup_->reconcile({config("b")});
    ASSERT_EQ(linkA->commands.size(), 1u);
    EXPECT_TRUE(linkA->commands[0].has_stop());
    ASSERT_EQ(launcher_.requests.size(), 2u);
    EXPECT_EQ(launcher_.requests[1].streamId, "b");

    // Reconciling again with the same config is a no-op for a running stream.
    sup_->reconcile({config("b")});
    EXPECT_EQ(launcher_.requests.size(), 2u);
}

TEST_F(SupervisorTest, FileOutsideMediaFolderFailsWithoutSpawning) {
    auto c = config("s1");
    c.mutable_input()->set_kind(v1::InputConfig::KIND_FILE);
    c.mutable_input()->set_media_scope("alice");
    c.mutable_input()->set_path("../bob/secret.mp4");
    sup_->startStream(c);
    EXPECT_TRUE(launcher_.requests.empty());
    EXPECT_EQ(sink_.last("s1").state(), v1::STREAM_STATE_FAILED);
}

TEST_F(SupervisorTest, CapacityLimit) {
    opts_.maxStreams = 1;
    sup_ = std::make_unique<Supervisor>(opts_, launcher_, sink_, [this] { return now_; });
    sup_->startStream(config("a"));
    sup_->startStream(config("b"));
    EXPECT_EQ(launcher_.requests.size(), 1u);
    EXPECT_EQ(sink_.last("b").state(), v1::STREAM_STATE_FAILED);
}
