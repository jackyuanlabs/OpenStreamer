#pragma once

#include <atomic>
#include <cstdint>

#include "openstreamer/v1/stream.pb.h"

namespace openstreamer::worker {

// Process exit codes (the manager uses them to decide whether a restart makes sense).
enum ExitCode : int {
    kExitOk = 0,           // stopped on request or input finished
    kExitConfig = 1,       // invalid configuration: restarting will not help
    kExitInput = 2,        // input could not be opened / read
    kExitOutput = 3,       // output could not be opened / written
    kExitManagerLost = 4,  // control connection to the manager broke
};

// Counters written by the pipeline thread and read by the heartbeat/stats thread.
struct WorkerStatus {
    std::atomic<int> state{v1::STREAM_STATE_STARTING};
    std::atomic<int64_t> lastProgressUnixMs{0};
    std::atomic<uint64_t> packetsOut{0};
    std::atomic<uint64_t> bytesOut{0};
    std::atomic<uint64_t> videoPacketsOut{0};
    std::atomic<int64_t> mediaTimeMs{0};
    std::atomic<int64_t> streamingSinceUnixMs{0};
    std::atomic<uint32_t> reconnects{0};

    v1::StreamState currentState() const { return static_cast<v1::StreamState>(state.load()); }
};

}  // namespace openstreamer::worker
