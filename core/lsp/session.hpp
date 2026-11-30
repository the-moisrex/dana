#pragma once

// Start a one-shot LSP client for a server entry: build the transport, connect,
// and run `initialize`. The caller owns the client and closes it when done.

#include "client.hpp"
#include "config.hpp"

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>

namespace dana::lsp {

    struct [[nodiscard]] session_options {
        server_config             server;
        std::filesystem::path     root;
        std::chrono::milliseconds timeout{30'000};
        bool                      verbose = false;
    };

    [[nodiscard]] std::unique_ptr<client> open_client(session_options const& opts, std::string& error);

} // namespace dana::lsp
