#include "Pipeline.h"

#include <algorithm>
#include <thread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/mathematics.h>
}

#include "openstreamer/Util.h"

namespace openstreamer::worker {

namespace {

// Like ffmpeg's -readrate_initial_burst default: the first 0.5 s of media is sent immediately so
// the receiver can fill its buffer, then reading is paced at 1x.
constexpr int64_t kInitialBurstUs = 500'000;
// If pacing falls further behind than this (blocked output, slow input), restart the clock
// instead of bursting to catch up.
constexpr int64_t kMaxLagUs = 1'000'000;
// After a stop request, allow this long to flush the muxer trailer.
constexpr int64_t kFlushTimeoutMs = 2'000;
// Returned by openInput/openOutput when a stop request interrupted them.
constexpr int kStopped = -1;

std::string avErr(int err) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(err, buf, sizeof(buf));
    return buf;
}

AVDictionary* toDict(const std::vector<std::pair<std::string, std::string>>& options) {
    AVDictionary* d = nullptr;
    for (const auto& [k, v] : options) av_dict_set(&d, k.c_str(), v.c_str(), 0);
    return d;
}

std::string describeInput(const v1::InputConfig& in) {
    return in.kind() == v1::InputConfig::KIND_FILE ? in.path() : in.url();
}

}  // namespace

Pipeline::Pipeline(v1::StreamConfig config, WorkerStatus& status, PipelineEvents events)
    : config_(std::move(config)), status_(status), events_(std::move(events)), originUs_(AV_NOPTS_VALUE) {}

Pipeline::~Pipeline() {
    closeOutput(false);
    avformat_close_input(&in_);
}

void Pipeline::requestStop() { stop_.store(true); }

int Pipeline::interruptCallback(void* opaque) {
    auto* self = static_cast<Pipeline*>(opaque);
    if (!self->stop_.load()) return 0;
    const int64_t deadline = self->flushDeadlineMs_.load();
    return (deadline == 0 || nowUnixMs() > deadline) ? 1 : 0;
}

void Pipeline::setState(v1::StreamState state, const std::string& message) {
    status_.state.store(state);
    if (events_.onState) events_.onState(state, message);
}

void Pipeline::log(v1::LogLevel level, const std::string& message) {
    if (events_.onLog) events_.onLog(level, message);
}

int Pipeline::run() {
    try {
        inputEp_ = buildInput(config_.input());
        outputEp_ = buildOutput(config_.output());
    } catch (const ConfigError& e) {
        setState(v1::STREAM_STATE_FAILED, std::string("invalid configuration: ") + e.what());
        return kExitConfig;
    }

    setState(v1::STREAM_STATE_STARTING, "opening input " + describeInput(config_.input()));
    int rc = openInput();
    if (rc == kExitOk) rc = openOutput();

    int result = kExitOk;
    std::string endMessage = "stopped on request";
    if (rc == kStopped) {
        // Fall through to the orderly stop below.
    } else if (rc != kExitOk) {
        result = rc;
    } else {
        AVPacket* pkt = av_packet_alloc();
        while (!stop_.load()) {
            int ret = av_read_frame(in_, pkt);
            if (ret == AVERROR(EAGAIN)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            if (ret < 0) {
                if (stop_.load()) break;
                if (ret == AVERROR_EOF && config_.input().loop()) {
                    const int64_t start = in_->start_time != AV_NOPTS_VALUE ? in_->start_time : 0;
                    ret = avformat_seek_file(in_, -1, INT64_MIN, start, start, 0);
                    if (ret >= 0) {
                        loopOffsetUs_ = timelineEndUs_;  // continue the timeline after the last packet
                        log(v1::LOG_LEVEL_INFO, "end of input reached, looping");
                        continue;
                    }
                    log(v1::LOG_LEVEL_WARNING, "cannot seek to the start for looping: " + avErr(ret));
                    ret = AVERROR_EOF;
                }
                if (ret == AVERROR_EOF) {
                    endMessage = "end of input";
                    break;
                }
                setState(v1::STREAM_STATE_FAILED, "input read error: " + avErr(ret));
                result = kExitInput;
                break;
            }

            ret = writePacket(pkt);
            if (ret >= 0) continue;
            if (stop_.load()) break;

            if (outputEp_.srtListener) {
                // The caller went away; keep the stream alive for the next one.
                log(v1::LOG_LEVEL_WARNING, "SRT peer disconnected (" + avErr(ret) + "), waiting for a new caller");
                closeOutput(false);
                if (stop_.load()) break;  // stop arrived while the old connection was closing
                status_.reconnects.fetch_add(1);
                rc = openOutput();
                if (rc == kStopped) break;
                if (rc != kExitOk) {
                    result = rc;
                    break;
                }
                waitKeyframe_ = true;
                paceStarted_ = false;
                continue;
            }
            setState(v1::STREAM_STATE_FAILED, "output write error: " + avErr(ret));
            result = kExitOutput;
            break;
        }
        av_packet_free(&pkt);
    }

    if (result == kExitOk) {
        if (stop_.load()) setState(v1::STREAM_STATE_STOPPING, "stopping");
        flushDeadlineMs_.store(nowUnixMs() + kFlushTimeoutMs);
        closeOutput(true);
        setState(v1::STREAM_STATE_STOPPED, endMessage);
    } else {
        closeOutput(false);
    }
    avformat_close_input(&in_);
    return result;
}

int Pipeline::openInput() {
    in_ = avformat_alloc_context();
    in_->interrupt_callback.callback = &Pipeline::interruptCallback;
    in_->interrupt_callback.opaque = this;

    AVDictionary* opts = toDict(inputEp_.options);
    int ret = avformat_open_input(&in_, inputEp_.url.c_str(), nullptr, &opts);  // frees in_ on failure
    av_dict_free(&opts);
    if (ret < 0) {
        if (stop_.load()) return kStopped;
        setState(v1::STREAM_STATE_FAILED,
                 "cannot open input " + describeInput(config_.input()) + ": " + avErr(ret));
        return kExitInput;
    }
    ret = avformat_find_stream_info(in_, nullptr);
    if (ret < 0) {
        if (stop_.load()) return kStopped;
        setState(v1::STREAM_STATE_FAILED, "cannot read stream info: " + avErr(ret));
        return kExitInput;
    }

    videoIn_ = av_find_best_stream(in_, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    const int audioIn = av_find_best_stream(in_, AVMEDIA_TYPE_AUDIO, -1, videoIn_, nullptr, 0);
    if (videoIn_ < 0) videoIn_ = -1;

    streamMap_.assign(in_->nb_streams, -1);
    selected_.clear();
    if (videoIn_ >= 0) selected_.push_back(videoIn_);
    if (audioIn >= 0) selected_.push_back(audioIn);
    if (selected_.empty()) {
        setState(v1::STREAM_STATE_FAILED, "input has no audio or video stream");
        return kExitInput;
    }

    std::string info = std::string("input opened: format ") + in_->iformat->name;
    if (in_->duration > 0) info += ", duration " + std::to_string(in_->duration / AV_TIME_BASE) + " s";
    for (int idx : selected_) {
        const AVCodecParameters* par = in_->streams[idx]->codecpar;
        info += std::string(", ") + av_get_media_type_string(par->codec_type) + " " + avcodec_get_name(par->codec_id);
        if (par->codec_type == AVMEDIA_TYPE_VIDEO) {
            info += " " + std::to_string(par->width) + "x" + std::to_string(par->height);
        }
    }
    log(v1::LOG_LEVEL_INFO, info);
    return kExitOk;
}

int Pipeline::openOutput() {
    int ret = avformat_alloc_output_context2(&out_, nullptr, outputEp_.format.c_str(), outputEp_.url.c_str());
    if (ret < 0 || !out_) {
        setState(v1::STREAM_STATE_FAILED, "cannot create " + outputEp_.format + " muxer: " + avErr(ret));
        return kExitOutput;
    }
    out_->interrupt_callback.callback = &Pipeline::interruptCallback;
    out_->interrupt_callback.opaque = this;

    for (int idx : selected_) {
        const AVStream* ist = in_->streams[idx];
        AVStream* ost = avformat_new_stream(out_, nullptr);
        if (!ost || avcodec_parameters_copy(ost->codecpar, ist->codecpar) < 0) {
            setState(v1::STREAM_STATE_FAILED, "cannot create output stream");
            return kExitOutput;
        }
        ost->codecpar->codec_tag = 0;  // let the muxer choose its own tag
        ost->time_base = ist->time_base;
        streamMap_[idx] = ost->index;
    }

    setState(v1::STREAM_STATE_WAITING_PEER,
             outputEp_.srtListener ? "waiting for an SRT caller on " + outputEp_.url
                                   : "connecting to " + outputEp_.url);

    if (!(out_->oformat->flags & AVFMT_NOFILE)) {
        AVDictionary* opts = toDict(outputEp_.options);
        ret = avio_open2(&out_->pb, outputEp_.url.c_str(), AVIO_FLAG_WRITE, &out_->interrupt_callback, &opts);
        const AVDictionaryEntry* e = nullptr;
        while ((e = av_dict_iterate(opts, e))) {
            log(v1::LOG_LEVEL_WARNING, std::string("output option not recognised: ") + e->key);
        }
        av_dict_free(&opts);
        if (ret < 0) {
            if (stop_.load()) return kStopped;
            setState(v1::STREAM_STATE_FAILED, "cannot open output " + outputEp_.url + ": " + avErr(ret));
            return kExitOutput;
        }
    }

    ret = avformat_write_header(out_, nullptr);
    if (ret < 0) {
        if (stop_.load()) return kStopped;
        setState(v1::STREAM_STATE_FAILED, "cannot write " + outputEp_.format + " header: " + avErr(ret));
        return kExitOutput;
    }
    headerWritten_ = true;

    const int64_t now = nowUnixMs();
    status_.lastProgressUnixMs.store(now);  // the stall watchdog starts counting from here
    if (status_.streamingSinceUnixMs.load() == 0) status_.streamingSinceUnixMs.store(now);
    setState(v1::STREAM_STATE_STREAMING, "streaming to " + outputEp_.url);
    return kExitOk;
}

void Pipeline::closeOutput(bool writeTrailer) {
    if (!out_) return;
    if (headerWritten_ && writeTrailer) {
        const int ret = av_write_trailer(out_);
        if (ret < 0) log(v1::LOG_LEVEL_WARNING, "error writing trailer: " + avErr(ret));
    }
    if (!(out_->oformat->flags & AVFMT_NOFILE)) avio_closep(&out_->pb);
    avformat_free_context(out_);
    out_ = nullptr;
    headerWritten_ = false;
}

void Pipeline::pace(int64_t mediaUs) {
    const auto now = std::chrono::steady_clock::now();
    if (!paceStarted_) {
        paceStarted_ = true;
        paceStart_ = now;
        paceBaseUs_ = mediaUs;
        return;
    }
    const int64_t mediaElapsedUs = mediaUs - paceBaseUs_;
    const int64_t wallElapsedUs =
        std::chrono::duration_cast<std::chrono::microseconds>(now - paceStart_).count();

    if (wallElapsedUs - mediaElapsedUs > kMaxLagUs) {
        paceStart_ = now;
        paceBaseUs_ = mediaUs;
        return;
    }
    int64_t waitUs = mediaElapsedUs - kInitialBurstUs - wallElapsedUs;
    while (waitUs > 0 && !stop_.load()) {
        const int64_t chunk = std::min<int64_t>(waitUs, 20'000);
        std::this_thread::sleep_for(std::chrono::microseconds(chunk));
        waitUs -= chunk;
    }
}

int Pipeline::writePacket(AVPacket* pkt) {
    const int inIdx = pkt->stream_index;
    if (inIdx < 0 || inIdx >= static_cast<int>(streamMap_.size()) || streamMap_[inIdx] < 0) {
        av_packet_unref(pkt);
        return 0;
    }
    const bool isVideo = inIdx == videoIn_;
    if (waitKeyframe_) {
        if (videoIn_ < 0 || (isVideo && (pkt->flags & AV_PKT_FLAG_KEY))) {
            waitKeyframe_ = false;
        } else {
            av_packet_unref(pkt);
            return 0;
        }
    }

    const AVStream* ist = in_->streams[inIdx];
    const AVStream* ost = out_->streams[streamMap_[inIdx]];

    const int64_t ts = pkt->dts != AV_NOPTS_VALUE ? pkt->dts : pkt->pts;
    if (ts != AV_NOPTS_VALUE) {
        const int64_t tsUs = av_rescale_q(ts, ist->time_base, AV_TIME_BASE_Q);
        if (originUs_ == AV_NOPTS_VALUE) originUs_ = tsUs;
        const int64_t mediaUs = tsUs - originUs_ + loopOffsetUs_;
        const int64_t durUs = pkt->duration > 0 ? av_rescale_q(pkt->duration, ist->time_base, AV_TIME_BASE_Q) : 0;
        timelineEndUs_ = std::max(timelineEndUs_, mediaUs + durUs);
        if (config_.input().realtime()) pace(mediaUs);
        status_.mediaTimeMs.store(mediaUs / 1000);
    }
    if (loopOffsetUs_ != 0) {
        const int64_t off = av_rescale_q(loopOffsetUs_, AV_TIME_BASE_Q, ist->time_base);
        if (pkt->pts != AV_NOPTS_VALUE) pkt->pts += off;
        if (pkt->dts != AV_NOPTS_VALUE) pkt->dts += off;
    }

    av_packet_rescale_ts(pkt, ist->time_base, ost->time_base);
    pkt->stream_index = ost->index;
    pkt->pos = -1;

    const int size = pkt->size;
    const int ret = av_interleaved_write_frame(out_, pkt);  // takes ownership of the payload
    if (ret < 0) return ret;

    status_.packetsOut.fetch_add(1);
    status_.bytesOut.fetch_add(static_cast<uint64_t>(size));
    if (isVideo) status_.videoPacketsOut.fetch_add(1);
    status_.lastProgressUnixMs.store(nowUnixMs());
    return 0;
}

}  // namespace openstreamer::worker
