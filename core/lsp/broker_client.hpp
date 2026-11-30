#pragma once

// Client side of the broker: locate the per-(root, server) socket, reuse a live
// broker, or spawn one and wait for it to listen. A connection carries one
// request at a time (the broker is sequential), which is all a prompt needs.

#include "config.hpp"
#include "protocol.hpp"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace dana::lsp {

    [[nodiscard]] std::filesystem::path broker_socket_path(std::filesystem::path const& root,
                                                           server_config const&         server);

    class [[nodiscard]] broker_connection {
      public:
        static std::unique_ptr<broker_connection> acquire(
          std::filesystem::path const& root,
          server_config const&         server,
          std::size_t                  idle_seconds,
          bool                         verbose,
          std::string&                 error);

        ~broker_connection();

        broker_connection(broker_connection const&)            = delete;
        broker_connection& operator=(broker_connection const&) = delete;
        broker_connection(broker_connection&&)                 = delete;
        broker_connection& operator=(broker_connection&&)      = delete;

        [[nodiscard]] json call(std::string_view method, json params, std::string& error);

      private:
        broker_connection() = default;

        int m_fd = -1;
    };

    // True when a broker is already listening for this (root, server).
    [[nodiscard]] bool broker_running(std::filesystem::path const& root, server_config const& server);

    // Ask a running broker to stop. Returns false when nothing was listening.
    [[nodiscard]] bool stop_broker(std::filesystem::path const& root, server_config const& server, std::string& error);

} // namespace dana::lsp
