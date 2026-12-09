#pragma once
// Translates protocol-level stream configuration into what libavformat needs: URL, (de)muxer
// name and AVOption key/value pairs. Pure C++ so it can be unit tested without ffmpeg.

#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "openstreamer/v1/stream.pb.h"

namespace openstreamer::worker {

struct ConfigError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct MediaEndpoint {
    std::string url;
    std::string format;  // muxer name for outputs; empty = probe (inputs)
    std::vector<std::pair<std::string, std::string>> options;
    bool srtListener = false;  // output only: accept a new caller after a disconnect
};

// Throws ConfigError.
MediaEndpoint buildInput(const v1::InputConfig& input);
MediaEndpoint buildOutput(const v1::OutputConfig& output);

}  // namespace openstreamer::worker
