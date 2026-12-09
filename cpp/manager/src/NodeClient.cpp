#include "NodeClient.h"

#include <fstream>
#include <sstream>

#include <spdlog/spdlog.h>

#include "openstreamer/Util.h"

namespace openstreamer::manager {

namespace {

std::string readFile(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read " + platform::pathToUtf8(p));
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

}  // namespace

NodeClient::NodeClient(const ManagerConfig& config) : config_(config), instanceId_(newUuid()) {}

NodeClient::~NodeClient() { stop(); }

void NodeClient::start() {
    runThread_ = std::thread([this] { run(); });
    heartbeatThread_ = std::thread([this] { heartbeatLoop(); });
}

void NodeClient::stop() {
    if (stopping_.exchange(true)) return;
    stopCv_.notify_all();
    {
        std::lock_guard lock(writeMutex_);
        if (context_) context_->TryCancel();
    }
    if (runThread_.joinable()) runThread_.join();
    if (heartbeatThread_.joinable()) heartbeatThread_.join();
}

bool NodeClient::waitFor(std::chrono::milliseconds d) {
    std::unique_lock lock(stopMutex_);
    return !stopCv_.wait_for(lock, d, [this] { return stopping_.load(); });
}

std::shared_ptr<grpc::Channel> NodeClient::makeChannel() {
    grpc::ChannelArguments args;
    // Detect dead connections even when no messages flow (NAT timeouts etc.).
    args.SetInt(GRPC_ARG_KEEPALIVE_TIME_MS, 20000);
    args.SetInt(GRPC_ARG_KEEPALIVE_TIMEOUT_MS, 10000);
    args.SetInt(GRPC_ARG_KEEPALIVE_PERMIT_WITHOUT_CALLS, 1);
    if (!config_.apiTls.enabled) {
        return grpc::CreateCustomChannel(config_.apiAddress, grpc::InsecureChannelCredentials(), args);
    }
    grpc::SslCredentialsOptions ssl;
    ssl.pem_root_certs = readFile(config_.apiTls.caCert);
    ssl.pem_cert_chain = readFile(config_.apiTls.clientCert);
    ssl.pem_private_key = readFile(config_.apiTls.clientKey);
    if (!config_.apiTls.serverNameOverride.empty()) {
        args.SetSslTargetNameOverride(config_.apiTls.serverNameOverride);
    }
    return grpc::CreateCustomChannel(config_.apiAddress, grpc::SslCredentials(ssl), args);
}

v1::NodeEvent NodeClient::buildRegister() {
    // Own sampler: metrics_ belongs to the heartbeat thread.
    platform::MetricsSampler sampler;
    const auto m = sampler.sample();
    v1::NodeEvent ev;
    auto* r = ev.mutable_register_();
    r->set_node_id(config_.nodeId);
    r->set_hostname(platform::hostname());
    r->set_version(OPENSTREAMER_VERSION);
    r->set_cpu_cores(m.cpuCores);
    r->set_memory_total_bytes(m.memoryTotalBytes);
    r->set_max_streams(static_cast<uint32_t>(config_.supervisor.maxStreams));
    r->set_media_root(platform::pathToUtf8(config_.supervisor.mediaRoot));
    r->set_listen_port_min(config_.listenPortMin);
    r->set_listen_port_max(config_.listenPortMax);
    r->set_instance_id(instanceId_);
    for (const auto& st : supervisor_->snapshot()) *r->add_running() = st;
    return ev;
}

void NodeClient::run() {
    auto backoff = std::chrono::milliseconds(1000);
    while (!stopping_.load()) {
        std::shared_ptr<grpc::Channel> channel;
        try {
            channel = makeChannel();
        } catch (const std::exception& e) {
            spdlog::error("cannot set up the API connection: {}", e.what());
            if (!waitFor(std::chrono::seconds(30))) break;
            continue;
        }
        auto stub = v1::NodeControl::NewStub(channel);
        grpc::ClientContext ctx;
        ctx.AddMetadata("authorization", "Bearer " + config_.apiToken);
        auto stream = stub->Connect(&ctx);
        {
            std::lock_guard lock(writeMutex_);
            context_ = &ctx;
        }
        if (stopping_.load()) ctx.TryCancel();

        bool ok = stream->Write(buildRegister());
        if (ok) {
            std::lock_guard lock(writeMutex_);
            stream_ = stream.get();
        }
        v1::NodeCommand cmd;
        bool registered = false;
        while (ok && stream->Read(&cmd)) {
            if (!registered) {
                registered = true;
                backoff = std::chrono::milliseconds(1000);
                spdlog::info("registered with the API Service at {} as node '{}'", config_.apiAddress, config_.nodeId);
            }
            dispatch(cmd);
        }
        {
            std::lock_guard lock(writeMutex_);
            stream_ = nullptr;
            context_ = nullptr;
        }
        const grpc::Status st = stream->Finish();
        if (stopping_.load()) break;
        if (st.error_code() == grpc::StatusCode::ALREADY_EXISTS) {
            // Another manager is using our node id (e.g. a copied manager.json), or the API has
            // not yet noticed that our previous connection died (within its node heartbeat TTL).
            // Keep retrying so this one takes over once the other is gone.
            spdlog::error("the API Service rejected this manager: {}. Retrying in 10 s", st.error_message());
            if (!waitFor(std::chrono::seconds(10))) break;
            continue;
        }
        spdlog::warn("API Service connection {}: {} (code {}); retrying in {} s; workers keep running",
                     registered ? "lost" : "failed", st.error_message(), static_cast<int>(st.error_code()),
                     backoff.count() / 1000);
        if (!waitFor(backoff)) break;
        backoff = std::min(backoff * 2, std::chrono::milliseconds(30000));
    }
}

void NodeClient::dispatch(const v1::NodeCommand& command) {
    switch (command.command_case()) {
        case v1::NodeCommand::kStart:
            supervisor_->startStream(command.start().config());
            break;
        case v1::NodeCommand::kStop:
            supervisor_->stopStream(command.stop().stream_id(), command.stop().reason());
            break;
        case v1::NodeCommand::kReconcile: {
            const auto& list = command.reconcile().desired();
            supervisor_->reconcile(std::vector<v1::StreamConfig>(list.begin(), list.end()));
            break;
        }
        default:
            break;
    }
}

void NodeClient::heartbeatLoop() {
    uint64_t seq = 0;
    while (waitFor(config_.nodeHeartbeatInterval)) {
        const auto m = metrics_.sample();
        v1::NodeEvent ev;
        auto* hb = ev.mutable_heartbeat();
        hb->set_seq(++seq);
        hb->set_cpu_percent(m.cpuPercent);
        hb->set_memory_used_bytes(m.memoryUsedBytes);
        hb->set_memory_total_bytes(m.memoryTotalBytes);
        hb->set_stream_count(static_cast<uint32_t>(supervisor_->streamCount()));
        publish(ev);
    }
}

void NodeClient::publish(const v1::NodeEvent& event) {
    std::lock_guard lock(writeMutex_);
    if (stream_) stream_->Write(event);  // dropped while disconnected; Register resyncs state
}

}  // namespace openstreamer::manager
