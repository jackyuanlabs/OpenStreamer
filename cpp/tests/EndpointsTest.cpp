#include <gtest/gtest.h>

#include <algorithm>

#include "Endpoints.h"

using namespace openstreamer;
using namespace openstreamer::worker;

namespace {

std::string option(const MediaEndpoint& ep, const std::string& key) {
    auto it = std::find_if(ep.options.begin(), ep.options.end(), [&](const auto& kv) { return kv.first == key; });
    return it == ep.options.end() ? "<unset>" : it->second;
}

v1::OutputConfig srtOutput(const std::string& url) {
    v1::OutputConfig o;
    o.set_protocol(v1::OutputConfig::PROTOCOL_SRT);
    o.set_url(url);
    return o;
}

}  // namespace

TEST(Endpoints, FileInputIsForcedToFileProtocol) {
    v1::InputConfig in;
    in.set_kind(v1::InputConfig::KIND_FILE);
    in.set_path("D:\\Media\\alice\\BigBunny.mp4");
    const auto ep = buildInput(in);
    EXPECT_EQ(ep.url, "file:D:\\Media\\alice\\BigBunny.mp4");
    EXPECT_EQ(option(ep, "protocol_whitelist"), "file");
}

TEST(Endpoints, UrlInputSchemesAreRestricted) {
    v1::InputConfig in;
    in.set_kind(v1::InputConfig::KIND_URL);
    in.set_url("rtmp://example.com/live/key");
    EXPECT_EQ(option(buildInput(in), "protocol_whitelist"), "rtmp,tcp");

    for (const char* bad : {"file:///etc/passwd", "concat:a|b", "http://169.254.169.254/", "nourl"}) {
        in.set_url(bad);
        EXPECT_THROW(buildInput(in), ConfigError) << bad;
    }
}

TEST(Endpoints, SrtListenerWithEncryption) {
    auto o = srtOutput("srt://127.0.0.1:9000");
    auto* srt = o.mutable_srt();
    srt->set_mode(v1::SrtOptions::MODE_LISTENER);
    srt->set_passphrase("0123456789abcdef");
    srt->set_pbkeylen(32);
    srt->set_streamid("#!::r=live/cam1");
    srt->set_latency_ms(200);

    const auto ep = buildOutput(o);
    EXPECT_EQ(ep.format, "mpegts");
    EXPECT_EQ(ep.url, "srt://127.0.0.1:9000");
    EXPECT_TRUE(ep.srtListener);
    EXPECT_EQ(option(ep, "mode"), "listener");
    EXPECT_EQ(option(ep, "passphrase"), "0123456789abcdef");
    EXPECT_EQ(option(ep, "pbkeylen"), "32");
    EXPECT_EQ(option(ep, "streamid"), "#!::r=live/cam1");
    EXPECT_EQ(option(ep, "latency"), "200000");  // microseconds
    EXPECT_EQ(option(ep, "protocol_whitelist"), "srt");
}

TEST(Endpoints, SrtDefaultsLeaveOptionsUnset) {
    const auto ep = buildOutput(srtOutput("srt://10.0.0.5:9000"));
    EXPECT_FALSE(ep.srtListener);
    EXPECT_EQ(option(ep, "mode"), "<unset>");
    EXPECT_EQ(option(ep, "passphrase"), "<unset>");
    EXPECT_EQ(option(ep, "pbkeylen"), "<unset>");
}

TEST(Endpoints, SrtValidation) {
    auto o = srtOutput("srt://127.0.0.1:9000");
    o.mutable_srt()->set_passphrase("short");
    EXPECT_THROW(buildOutput(o), ConfigError);

    o = srtOutput("srt://127.0.0.1:9000");
    o.mutable_srt()->set_pbkeylen(20);
    EXPECT_THROW(buildOutput(o), ConfigError);

    EXPECT_THROW(buildOutput(srtOutput("srt://127.0.0.1:9000?mode=listener")), ConfigError);
    EXPECT_THROW(buildOutput(srtOutput("rtmp://127.0.0.1/live")), ConfigError);
}

TEST(Endpoints, RtmpOutputUsesFlv) {
    v1::OutputConfig o;
    o.set_protocol(v1::OutputConfig::PROTOCOL_RTMP);
    o.set_url("rtmps://live.example.com/app/streamkey");
    const auto ep = buildOutput(o);
    EXPECT_EQ(ep.format, "flv");
    EXPECT_FALSE(ep.srtListener);

    o.set_url("srt://x:1");
    EXPECT_THROW(buildOutput(o), ConfigError);
}
