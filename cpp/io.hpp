#pragma once

#include <atomic>
#include <filesystem>
#include <string>
#include <unistd.h>

namespace dana::cpp_core {

    // A per-process, per-call temporary path next to `destination`. Two
    // `.cpp.core` processes building the same cache concurrently must not write
    // the same `.tmp` file, so the name carries the pid and an atomic counter.
    // todo: generalize this, and put this into `core/fs` file
    [[nodiscard]] inline std::filesystem::path unique_temp_path(std::filesystem::path const& destination) {
        static std::atomic<unsigned long> counter{0};
        auto const                        serial = counter.fetch_add(1, std::memory_order_relaxed);
        auto const                        pid    = static_cast<unsigned long>(::getpid());
        auto const                        name =
          destination.filename().string() + ".tmp." + std::to_string(pid) + "." + std::to_string(serial);
        return destination.parent_path() / name;
    }

} // namespace dana::cpp_core
