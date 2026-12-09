#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <string>
#include <vector>

#include "Endpoints.h"
#include "WorkerStatus.h"
#include "openstreamer/v1/stream.pb.h"

struct AVFormatContext;
struct AVPacket;

namespace openstreamer::worker {

struct PipelineEvents {
    std::function<void(v1::StreamState, const std::string&)> onState;
    std::function<void(v1::LogLevel, const std::string&)> onLog;
};

// Phase 1 pipeline: demux -> stream copy -> mux (equivalent to `ffmpeg [-re] -i IN -c copy -f
// mpegts|flv OUT`). Picks the best video and best audio stream, like ffmpeg's default mapping.
class Pipeline {
public:
    Pipeline(v1::StreamConfig config, WorkerStatus& status, PipelineEvents events);
    ~Pipeline();
    Pipeline(const Pipeline&) = delete;
    Pipeline& operator=(const Pipeline&) = delete;

    // Blocks until the input ends, an error occurs or requestStop() is called.
    // Returns an ExitCode.
    int run();

    // Thread-safe; also aborts blocking I/O (e.g. an SRT listener waiting for a caller).
    void requestStop();

private:
    static int interruptCallback(void* opaque);

    int openInput();
    int openOutput();
    void closeOutput(bool writeTrailer);
    int writePacket(AVPacket* pkt);
    void pace(int64_t mediaUs);
    void setState(v1::StreamState state, const std::string& message);
    void log(v1::LogLevel level, const std::string& message);

    v1::StreamConfig config_;
    WorkerStatus& status_;
    PipelineEvents events_;
    MediaEndpoint inputEp_;
    MediaEndpoint outputEp_;

    std::atomic<bool> stop_{false};
    // While flushing the trailer after a stop, I/O is allowed until this deadline.
    std::atomic<int64_t> flushDeadlineMs_{0};

    AVFormatContext* in_ = nullptr;
    AVFormatContext* out_ = nullptr;
    bool headerWritten_ = false;
    std::vector<int> selected_;   // input stream indices that are forwarded
    std::vector<int> streamMap_;  // input stream index -> output stream index, or -1
    int videoIn_ = -1;
    bool waitKeyframe_ = false;   // after an SRT reconnect: drop until the next video keyframe

    // Timeline (microseconds). mediaUs = tsUs - originUs_ + loopOffsetUs_.
    int64_t originUs_;
    int64_t loopOffsetUs_ = 0;
    int64_t timelineEndUs_ = 0;   // max (mediaUs + duration) written so far

    // Real-time pacing (-re): media position paceBaseUs_ corresponds to wall time paceStart_.
    std::chrono::steady_clock::time_point paceStart_;
    int64_t paceBaseUs_ = 0;
    bool paceStarted_ = false;
};

}  // namespace openstreamer::worker
