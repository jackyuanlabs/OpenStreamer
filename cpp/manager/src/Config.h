#pragma once

#include <filesystem>
#include <string>

#include "Supervisor.h"

namespace openstreamer::manager {

struct TlsConfig {
    bool enabled = false;
    std::filesystem::path caCert;      // CA that signed the API Service certificate
    std::filesystem::path clientCert;  // this node's certificate (mTLS)
    std::filesystem::path clientKey;
    std::string serverNameOverride;    // optional: expected name in the server certificate
};

struct ManagerConfig {
    std::string nodeId;
    std::string apiAddress = "127.0.0.1:50061";
    std::string apiToken;               // node token, sent as "authorization: Bearer ..."
    TlsConfig apiTls;
    std::string workerListen = "127.0.0.1:0";
    std::filesystem::path workerPath;   // OpenStreamer executable
    std::filesystem::path logDir;       // per-stream worker logs
    std::string workerLogLevel = "info";
    uint32_t listenPortMin = 9000;
    uint32_t listenPortMax = 9099;
    std::chrono::milliseconds nodeHeartbeatInterval{2000};
    SupervisorOptions supervisor;
};

// Loads manager.json. Relative paths are resolved against the config file's folder.
// Throws std::runtime_error.
ManagerConfig loadConfig(const std::filesystem::path& file);

}  // namespace openstreamer::manager
