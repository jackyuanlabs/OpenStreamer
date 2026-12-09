#pragma once

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

#include <grpcpp/grpcpp.h>

#include "Config.h"
#include "Supervisor.h"
#include "openstreamer/v1/node.grpc.pb.h"

namespace openstreamer::manager {

// The manager's connection to the API Service (NodeControl.Connect). Dials out, registers,
// forwards supervisor events and executes commands; reconnects with backoff. Workers keep
// running while the API Service is unreachable.
class NodeClient final : public EventSink {
public:
    explicit NodeClient(const ManagerConfig& config);
    ~NodeClient() override;

    void setSupervisor(Supervisor* supervisor) { supervisor_ = supervisor; }
    void start();
    void stop();

    void publish(const v1::NodeEvent& event) override;

private:
    void run();
    void heartbeatLoop();
    std::shared_ptr<grpc::Channel> makeChannel();
    v1::NodeEvent buildRegister();
    void dispatch(const v1::NodeCommand& command);
    bool waitFor(std::chrono::milliseconds d);  // false if stopping

    const ManagerConfig& config_;
    const std::string instanceId_;  // random per process; see NodeRegister.instance_id
    Supervisor* supervisor_ = nullptr;

    std::mutex writeMutex_;
    grpc::ClientReaderWriter<v1::NodeEvent, v1::NodeCommand>* stream_ = nullptr;  // when connected
    grpc::ClientContext* context_ = nullptr;

    std::mutex stopMutex_;
    std::condition_variable stopCv_;
    std::atomic<bool> stopping_{false};
    std::thread runThread_;
    std::thread heartbeatThread_;
    platform::MetricsSampler metrics_;
};

}  // namespace openstreamer::manager
