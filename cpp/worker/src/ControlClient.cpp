#include "ControlClient.h"

#include <condition_variable>

#include <spdlog/spdlog.h>

#include "openstreamer/Platform.h"

namespace openstreamer::worker {

ControlClient::ControlClient(std::string address, std::string workerId, std::string token)
    : address_(std::move(address)), workerId_(std::move(workerId)), token_(std::move(token)) {}

ControlClient::~ControlClient() {
    if (context_) context_->TryCancel();
    if (reader_.joinable()) reader_.join();
}

std::optional<v1::WorkerStart> ControlClient::connect(std::chrono::milliseconds timeout) {
    // The manager listens on loopback only; the per-worker token authenticates us.
    channel_ = grpc::CreateChannel(address_, grpc::InsecureChannelCredentials());
    const auto deadline = std::chrono::system_clock::now() + timeout;
    if (!channel_->WaitForConnected(deadline)) {
        spdlog::error("cannot connect to manager at {}", address_);
        return std::nullopt;
    }
    stub_ = v1::WorkerControl::NewStub(channel_);
    context_ = std::make_unique<grpc::ClientContext>();
    stream_ = stub_->Connect(context_.get());

    v1::WorkerEvent hello;
    auto* h = hello.mutable_hello();
    h->set_worker_id(workerId_);
    h->set_token(token_);
    h->set_pid(platform::currentPid());
    h->set_version(OPENSTREAMER_VERSION);
    if (!stream_->Write(hello)) {
        spdlog::error("manager closed the connection during hello");
        return std::nullopt;
    }

    // Read() has no timeout of its own: cancel the call if the start command does not arrive.
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    std::thread watchdog([&] {
        std::unique_lock lock(m);
        if (!cv.wait_until(lock, deadline, [&] { return done; })) context_->TryCancel();
    });
    v1::ManagerCommand cmd;
    const bool ok = stream_->Read(&cmd);
    {
        std::lock_guard lock(m);
        done = true;
    }
    cv.notify_one();
    watchdog.join();

    if (!ok) {
        const grpc::Status st = stream_->Finish();
        spdlog::error("manager rejected the worker: {} ({})", st.error_message(), static_cast<int>(st.error_code()));
        return std::nullopt;
    }
    if (!cmd.has_start()) {
        spdlog::error("expected a start command from the manager");
        return std::nullopt;
    }
    return cmd.start();
}

void ControlClient::startReader(std::function<void(const v1::ManagerCommand&)> onCommand,
                                std::function<void()> onDisconnect) {
    reader_ = std::thread([this, onCommand = std::move(onCommand), onDisconnect = std::move(onDisconnect)] {
        v1::ManagerCommand cmd;
        while (stream_->Read(&cmd)) onCommand(cmd);
        readerFinished_.store(true);
        if (!closing_.load()) onDisconnect();
    });
}

bool ControlClient::send(const v1::WorkerEvent& event) {
    std::lock_guard lock(writeMutex_);
    if (!stream_ || writesDone_) return false;
    return stream_->Write(event);
}

void ControlClient::close() {
    if (!stream_) return;
    closing_.store(true);
    {
        std::lock_guard lock(writeMutex_);
        if (!writesDone_) {
            stream_->WritesDone();
            writesDone_ = true;
        }
    }
    if (!reader_.joinable()) {
        context_->TryCancel();
    } else {
        // The manager ends the call once it has seen our half-close. Don't hang forever on it.
        for (int i = 0; i < 40 && !readerFinished_.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        if (!readerFinished_.load()) context_->TryCancel();
        reader_.join();
    }
    stream_->Finish();
    std::lock_guard lock(writeMutex_);
    stream_.reset();
}

}  // namespace openstreamer::worker
