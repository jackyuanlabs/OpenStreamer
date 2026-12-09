#pragma once

#include <filesystem>
#include <string>

namespace openstreamer::manager {

// Resolves a user-supplied media path on this node and enforces that it stays inside the user's
// media folder: <mediaRoot>/<scope>/<relative>. Symlinks and ".." are resolved before the
// containment check. Returns the canonical absolute path of an existing regular file.
// Throws std::runtime_error with a user-presentable message otherwise.
std::filesystem::path resolveMediaPath(const std::filesystem::path& mediaRoot, const std::string& scope,
                                       const std::string& relative);

}  // namespace openstreamer::manager
