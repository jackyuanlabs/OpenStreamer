#pragma once

#include <chrono>
#include <cstdint>
#include <string>

#include <spdlog/spdlog.h>

#include "openstreamer/v1/stream.pb.h"

namespace openstreamer {

// Milliseconds since the Unix epoch (wall clock; used in protocol messages).
int64_t nowUnixMs();

// Monotonic clock for timeouts and watchdogs.
using SteadyClock = std::chrono::steady_clock;
using SteadyTime = SteadyClock::time_point;

// Cryptographically random lowercase hex string of `bytes` random bytes.
std::string randomHex(size_t bytes);
// Random RFC 4122 version 4 UUID.
std::string newUuid();

// Constant-time comparison for secrets.
bool constantTimeEquals(const std::string& a, const std::string& b);

// Console logger with a consistent pattern. `name` shows up in each line.
void initLogging(const std::string& name, spdlog::level::level_enum level);

const char* stateName(v1::StreamState state);

}  // namespace openstreamer
