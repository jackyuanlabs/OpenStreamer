#include "WorkerServer.h"

#include <mutex>
#include <stdexcept>

#include <spdlog/spdlog.h>

namespace openstreamer::manager {

namespace {

using Stream = grpc::ServerReaderWriter<v1::ManagerCommand, v1::WorkerEvent>;

// Valid only while the RPC handler runs; close() is called before it returns, after which
// send()/cancel() become no-ops.
class GrpcWorkerLink final : public WorkerLink {
public:
    GrpcWorkerLink(grpc::ServerContext* ctx, Stream* stream) : ctx_(ctx), stream_(stream) {}

    bool send(const v1::ManagerCommand& command) override {
        std::lock_guard lock(m_);
        return !closed_ && stream_->Write(command);
    }

    void cancel() override {
        std::lock_guard lock(m_);
        if (!closed_) ctx_->TryCancel();
    }

    void close() {
        std::lock_guard lock(m_);
        closed_ = true;
    }

private:
    std::mutex m_;
    bool closed_ = false;
    grpc::ServerContext* ctx_;
    Stream* stream_;
};

}  // namespace

class WorkerServer::Service final : public v1::WorkerControl::Service {
public:
    explicit Service(Supervisor& supervisor) : supervisor_(supervisor) {}

    grpc::Status Connect(grpc::ServerContext* ctx, Stream* stream) override {
        v1::WorkerEvent ev;
        if (!stream->Read(&ev) || !ev.has_hello()) {
            return {grpc::StatusCode::INVALID_ARGUMENT, "expected WorkerHello"};
        }
        const std::string workerId = ev.hello().worker_id();
        auto link = std::make_shared<GrpcWorkerLink>(ctx, stream);
        auto start = supervisor_.attachWorker(ev.hello(), link);
        if (!start) return {grpc::StatusCode::UNAUTHENTICATED, "unknown worker or invalid token"};

        v1::ManagerCommand cmd;
        *cmd.mutable_start() = std::move(*start);
        if (link->send(cmd)) {
            while (stream->Read(&ev)) supervisor_.onWorkerEvent(workerId, ev);
        }
        link->close();
        supervisor_.detachWorker(workerId, link.get());
        return grpc::Status::OK;
    }

private:
    Supervisor& supervisor_;
};

WorkerServer::WorkerServer(Supervisor& supervisor) : service_(std::make_unique<Service>(supervisor)) {}

WorkerServer::~WorkerServer() { shutdown(); }

int WorkerServer::start(const std::string& address) {
    grpc::ServerBuilder builder;
    int port = 0;
    // Loopback only, no TLS: workers authenticate with their single-use token.
    builder.AddListeningPort(address, grpc::InsecureServerCredentials(), &port);
    builder.RegisterService(service_.get());
    server_ = builder.BuildAndStart();
    if (!server_ || port == 0) throw std::runtime_error("cannot listen for workers on " + address);
    spdlog::info("worker control listening on port {}", port);
    return port;
}

void WorkerServer::shutdown() {
    if (server_) {
        server_->Shutdown(std::chrono::system_clock::now() + std::chrono::seconds(2));
        server_.reset();
    }
}

}  // namespace openstreamer::manager
