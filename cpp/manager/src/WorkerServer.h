#pragma once

#include <memory>
#include <string>

#include <grpcpp/grpcpp.h>

#include "Supervisor.h"
#include "openstreamer/v1/worker.grpc.pb.h"

namespace openstreamer::manager {

// Hosts WorkerControl on loopback. Each worker holds one Connect stream, served on its own
// thread of gRPC's synchronous server.
class WorkerServer {
public:
    explicit WorkerServer(Supervisor& supervisor);
    ~WorkerServer();

    // Binds `address` (e.g. "127.0.0.1:0") and returns the bound port.
    int start(const std::string& address);
    void shutdown();

private:
    class Service;
    std::unique_ptr<Service> service_;
    std::unique_ptr<grpc::Server> server_;
};

}  // namespace openstreamer::manager
