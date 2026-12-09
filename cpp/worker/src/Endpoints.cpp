#include "Endpoints.h"

#include <algorithm>
#include <cctype>

namespace openstreamer::worker {

namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string schemeOf(const std::string& url) {
    const auto pos = url.find("://");
    if (pos == std::string::npos || pos == 0) return {};
    return lower(url.substr(0, pos));
}

// Protocols libavformat may open for each accepted URL scheme. Restricting this blocks tricks
// such as file:, concat: or subfile: URLs reaching the filesystem.
const char* inputWhitelist(const std::string& scheme) {
    if (scheme == "rtmp") return "rtmp,tcp";
    if (scheme == "rtmps") return "rtmps,tls,tcp";
    if (scheme == "srt") return "srt";
    if (scheme == "udp") return "udp";
    if (scheme == "rtp") return "rtp,udp";
    if (scheme == "tcp") return "tcp";
    return nullptr;
}

}  // namespace

MediaEndpoint buildInput(const v1::InputConfig& input) {
    MediaEndpoint ep;
    switch (input.kind()) {
        case v1::InputConfig::KIND_FILE:
            if (input.path().empty()) throw ConfigError("input file path is empty");
            // "file:" prefix: a path like "C:\x" or "concat:..." must never be parsed as a
            // protocol name.
            ep.url = "file:" + input.path();
            ep.options.emplace_back("protocol_whitelist", "file");
            break;
        case v1::InputConfig::KIND_URL: {
            const std::string scheme = schemeOf(input.url());
            const char* whitelist = inputWhitelist(scheme);
            if (!whitelist) throw ConfigError("unsupported input URL scheme '" + scheme + "'");
            ep.url = input.url();
            ep.options.emplace_back("protocol_whitelist", whitelist);
            break;
        }
        default:
            throw ConfigError("input kind not specified");
    }
    return ep;
}

MediaEndpoint buildOutput(const v1::OutputConfig& output) {
    MediaEndpoint ep;
    const std::string scheme = schemeOf(output.url());
    switch (output.protocol()) {
        case v1::OutputConfig::PROTOCOL_SRT: {
            if (scheme != "srt") throw ConfigError("SRT output URL must start with srt://");
            if (output.url().find('?') != std::string::npos) {
                throw ConfigError("SRT output URL must not contain query options; use the SRT settings");
            }
            ep.url = output.url();
            ep.format = "mpegts";
            ep.options.emplace_back("protocol_whitelist", "srt");

            const auto& srt = output.srt();
            switch (srt.mode()) {
                case v1::SrtOptions::MODE_CALLER: ep.options.emplace_back("mode", "caller"); break;
                case v1::SrtOptions::MODE_LISTENER:
                    ep.options.emplace_back("mode", "listener");
                    ep.srtListener = true;
                    break;
                case v1::SrtOptions::MODE_RENDEZVOUS: ep.options.emplace_back("mode", "rendezvous"); break;
                default: break;  // libsrt default: caller
            }
            if (!srt.passphrase().empty()) {
                const auto n = srt.passphrase().size();
                if (n < 10 || n > 79) throw ConfigError("SRT passphrase must be 10 to 79 characters");
                ep.options.emplace_back("passphrase", srt.passphrase());
            }
            if (srt.pbkeylen() != 0) {
                if (srt.pbkeylen() != 16 && srt.pbkeylen() != 24 && srt.pbkeylen() != 32) {
                    throw ConfigError("SRT key length must be 16, 24 or 32 bytes");
                }
                ep.options.emplace_back("pbkeylen", std::to_string(srt.pbkeylen()));
            }
            if (!srt.streamid().empty()) {
                if (srt.streamid().size() > 512) throw ConfigError("SRT stream ID longer than 512 characters");
                ep.options.emplace_back("streamid", srt.streamid());
            }
            if (srt.latency_ms() != 0) {
                // libavformat's "latency" option is in microseconds.
                ep.options.emplace_back("latency", std::to_string(uint64_t(srt.latency_ms()) * 1000));
            }
            break;
        }
        case v1::OutputConfig::PROTOCOL_RTMP:
            if (scheme != "rtmp" && scheme != "rtmps") {
                throw ConfigError("RTMP output URL must start with rtmp:// or rtmps://");
            }
            ep.url = output.url();
            ep.format = "flv";
            ep.options.emplace_back("protocol_whitelist", "rtmp,rtmps,tcp,tls");
            break;
        default:
            throw ConfigError("output protocol not specified");
    }
    return ep;
}

}  // namespace openstreamer::worker
