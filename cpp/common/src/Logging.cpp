#include <spdlog/sinks/stdout_color_sinks.h>

#include "openstreamer/Util.h"

namespace openstreamer {

void initLogging(const std::string& name, spdlog::level::level_enum level) {
    // stderr: the manager redirects a worker's stdout/stderr into a per-stream crash log.
    auto logger = spdlog::stderr_color_mt(name);
    logger->set_pattern("%Y-%m-%d %H:%M:%S.%e [%n] [%^%l%$] %v");
    logger->set_level(level);
    logger->flush_on(spdlog::level::warn);
    spdlog::set_default_logger(logger);
    spdlog::flush_every(std::chrono::seconds(2));
}

}  // namespace openstreamer
