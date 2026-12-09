#pragma once

#include <functional>
#include <string>

#include "openstreamer/v1/stream.pb.h"

namespace openstreamer::worker {

using LogSink = std::function<void(v1::LogLevel level, const std::string& message)>;

// Routes av_log output to `sink` (line-assembled, rate-limited to ~20 lines/s). `avLevel` is
// the most verbose ffmpeg level forwarded (e.g. AV_LOG_WARNING). The sink must be thread-safe:
// ffmpeg logs from internal threads too.
void installFfmpegLog(LogSink sink, int avLevel);

}  // namespace openstreamer::worker
