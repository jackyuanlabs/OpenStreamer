#include <gtest/gtest.h>

#include <fstream>

#include "MediaPath.h"
#include "openstreamer/Util.h"

namespace fs = std::filesystem;
using openstreamer::manager::resolveMediaPath;

class MediaPathTest : public ::testing::Test {
protected:
    void SetUp() override {
        root_ = fs::temp_directory_path() / ("os-media-" + openstreamer::randomHex(6));
        fs::create_directories(root_ / "alice" / "shows");
        fs::create_directories(root_ / "bob");
        std::ofstream(root_ / "alice" / "shows" / "a.mp4") << "x";
        std::ofstream(root_ / "bob" / "b.mp4") << "x";
    }
    void TearDown() override { fs::remove_all(root_); }
    fs::path root_;
};

TEST_F(MediaPathTest, ResolvesFileInsideUserFolder) {
    const auto p = resolveMediaPath(root_, "alice", "shows/a.mp4");
    EXPECT_EQ(p, fs::weakly_canonical(root_ / "alice" / "shows" / "a.mp4"));
}

TEST_F(MediaPathTest, RejectsTraversalAndAbsolutePaths) {
    EXPECT_THROW(resolveMediaPath(root_, "alice", "../bob/b.mp4"), std::runtime_error);
    EXPECT_THROW(resolveMediaPath(root_, "alice", "shows/../../bob/b.mp4"), std::runtime_error);
    EXPECT_THROW(resolveMediaPath(root_, "alice", (root_ / "bob" / "b.mp4").string()), std::runtime_error);
#ifdef _WIN32
    EXPECT_THROW(resolveMediaPath(root_, "alice", "C:\\Windows\\win.ini"), std::runtime_error);
    EXPECT_THROW(resolveMediaPath(root_, "alice", "\\\\server\\share\\x.mp4"), std::runtime_error);
#endif
}

TEST_F(MediaPathTest, RejectsBadScopes) {
    EXPECT_THROW(resolveMediaPath(root_, "", "b.mp4"), std::runtime_error);
    EXPECT_THROW(resolveMediaPath(root_, "..", "bob/b.mp4"), std::runtime_error);
    EXPECT_THROW(resolveMediaPath(root_, "alice/../bob", "b.mp4"), std::runtime_error);
}

TEST_F(MediaPathTest, RejectsMissingFilesAndDirectories) {
    EXPECT_THROW(resolveMediaPath(root_, "alice", "missing.mp4"), std::runtime_error);
    EXPECT_THROW(resolveMediaPath(root_, "alice", "shows"), std::runtime_error);
}
