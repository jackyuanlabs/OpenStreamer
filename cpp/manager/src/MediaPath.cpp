#include "MediaPath.h"

#include <algorithm>
#include <stdexcept>

#include "openstreamer/Platform.h"

namespace fs = std::filesystem;

namespace openstreamer::manager {

namespace {

bool isWithin(const fs::path& base, const fs::path& candidate) {
    auto b = base.begin();
    auto c = candidate.begin();
    for (; b != base.end(); ++b, ++c) {
        if (c == candidate.end() || *b != *c) return false;
    }
    return c != candidate.end();  // strictly below base
}

}  // namespace

fs::path resolveMediaPath(const fs::path& mediaRoot, const std::string& scope, const std::string& relative) {
    if (mediaRoot.empty()) throw std::runtime_error("this node has no media root configured");
    if (scope.empty() || scope == "." || scope == ".." ||
        scope.find_first_of("/\\:") != std::string::npos) {
        throw std::runtime_error("invalid media folder");
    }
    if (relative.empty()) throw std::runtime_error("input file path is empty");

    const fs::path rel = platform::utf8ToPath(relative);
    if (rel.has_root_name() || rel.has_root_directory()) {
        throw std::runtime_error("input file path must be relative to your media folder");
    }
    if (std::any_of(rel.begin(), rel.end(), [](const fs::path& part) { return part == ".."; })) {
        throw std::runtime_error("input file path must not contain '..'");
    }

    std::error_code ec;
    const fs::path base = fs::weakly_canonical(mediaRoot / platform::utf8ToPath(scope), ec);
    if (ec) throw std::runtime_error("media folder is not accessible");
    const fs::path full = fs::weakly_canonical(base / rel, ec);  // resolves symlinks
    if (ec || !isWithin(base, full)) {
        throw std::runtime_error("input file path is outside your media folder");
    }
    if (!fs::is_regular_file(full, ec)) {
        throw std::runtime_error("input file not found: " + relative);
    }
    return full;
}

}  // namespace openstreamer::manager
