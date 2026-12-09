#include "openstreamer/Util.h"

namespace openstreamer {

int64_t nowUnixMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

const char* stateName(v1::StreamState state) {
    switch (state) {
        case v1::STREAM_STATE_STARTING: return "starting";
        case v1::STREAM_STATE_WAITING_PEER: return "waiting_peer";
        case v1::STREAM_STATE_STREAMING: return "streaming";
        case v1::STREAM_STATE_STOPPING: return "stopping";
        case v1::STREAM_STATE_STOPPED: return "stopped";
        case v1::STREAM_STATE_FAILED: return "failed";
        case v1::STREAM_STATE_RESTARTING: return "restarting";
        default: return "unspecified";
    }
}

}  // namespace openstreamer
