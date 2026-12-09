#include "Config.h"

#include <fstream>
#include <stdexcept>

#include <nlohmann/json.hpp>

#include "openstreamer/Platform.h"

namespace openstreamer::manager {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

fs::path resolvePath(const fs::path& base, const std::string& value) {
    fs::path p = platform::utf8ToPath(value);
    return p.is_absolute() ? p : base / p;
}

std::chrono::milliseconds ms(const json& j, const char* key, std::chrono::milliseconds def) {
    return j.contains(key) ? std::chrono::milliseconds(j.at(key).get<int64_t>()) : def;
}

bool isLoopback(const std::string& address) {
    return address.rfind("127.0.0.1:", 0) == 0 || address.rfind("localhost:", 0) == 0 ||
           address.rfind("[::1]:", 0) == 0;
}

}  // namespace

ManagerConfig loadConfig(const fs::path& file) {
    std::ifstream in(file);
    if (!in) throw std::runtime_error("cannot read config file " + platform::pathToUtf8(file));
    json j;
    try {
        j = json::parse(in, nullptr, true, /*ignore_comments=*/true);
    } catch (const std::exception& e) {
        throw std::runtime_error("invalid JSON in " + platform::pathToUtf8(file) + ": " + e.what());
    }
    const fs::path base = fs::absolute(file).parent_path();

    ManagerConfig c;
    try {
        c.nodeId = j.value("nodeId", platform::hostname());

        const json api = j.value("api", json::object());
        c.apiAddress = api.value("address", c.apiAddress);
        c.apiToken = api.value("token", "");
        if (c.apiToken.empty()) throw std::runtime_error("api.token is required");
        const json tls = api.value("tls", json::object());
        c.apiTls.enabled = tls.value("enabled", false);
        if (c.apiTls.enabled) {
            c.apiTls.caCert = resolvePath(base, tls.at("caCert").get<std::string>());
            c.apiTls.clientCert = resolvePath(base, tls.at("clientCert").get<std::string>());
            c.apiTls.clientKey = resolvePath(base, tls.at("clientKey").get<std::string>());
            c.apiTls.serverNameOverride = tls.value("serverNameOverride", "");
        } else if (!isLoopback(c.apiAddress)) {
            throw std::runtime_error("api.tls must be enabled when the API Service is not on loopback");
        }

        c.workerListen = j.value("workerListen", c.workerListen);
        if (!isLoopback(c.workerListen)) throw std::runtime_error("workerListen must be a loopback address");
#ifdef _WIN32
        const char* workerExe = "OpenStreamer.exe";
#else
        const char* workerExe = "OpenStreamer";
#endif
        c.workerPath = j.contains("workerPath") ? resolvePath(base, j.at("workerPath").get<std::string>())
                                                : platform::executableDir() / workerExe;
        c.logDir = resolvePath(base, j.value("logDir", "logs"));
        c.workerLogLevel = j.value("workerLogLevel", c.workerLogLevel);

        const json ports = j.value("listenPorts", json::object());
        c.listenPortMin = ports.value("min", c.listenPortMin);
        c.listenPortMax = ports.value("max", c.listenPortMax);
        c.nodeHeartbeatInterval = ms(j, "nodeHeartbeatIntervalMs", c.nodeHeartbeatInterval);

        auto& s = c.supervisor;
        if (!j.contains("mediaRoot")) throw std::runtime_error("mediaRoot is required");
        s.mediaRoot = resolvePath(base, j.at("mediaRoot").get<std::string>());
        s.maxStreams = j.value("maxStreams", s.maxStreams);
        const json w = j.value("watchdog", json::object());
        s.heartbeatInterval = ms(w, "heartbeatIntervalMs", s.heartbeatInterval);
        s.heartbeatTtl = ms(w, "heartbeatTtlMs", s.heartbeatTtl);
        s.registrationTimeout = ms(w, "registrationTimeoutMs", s.registrationTimeout);
        s.stallTimeout = ms(w, "stallTimeoutMs", s.stallTimeout);
        s.stopTimeout = ms(w, "stopTimeoutMs", s.stopTimeout);
        const json r = j.value("restart", json::object());
        s.initialBackoff = ms(r, "initialBackoffMs", s.initialBackoff);
        s.maxBackoff = ms(r, "maxBackoffMs", s.maxBackoff);
        s.maxRestarts = r.value("maxRestarts", s.maxRestarts);
        s.restartWindow = ms(r, "windowMs", s.restartWindow);
    } catch (const nlohmann::json::exception& e) {
        throw std::runtime_error(std::string("invalid manager config: ") + e.what());
    }
    if (c.supervisor.heartbeatTtl <= c.supervisor.heartbeatInterval) {
        throw std::runtime_error("watchdog.heartbeatTtlMs must be larger than heartbeatIntervalMs");
    }
    return c;
}

}  // namespace openstreamer::manager
