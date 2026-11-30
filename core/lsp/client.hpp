#pragma once

// A JSON-RPC LSP client over a transport. It owns the request ids, answers the
// server's own requests (configuration, workspace folders, capability
// registration), records `publishDiagnostics`, and keeps a full-text document
// cache so an operation can open a file, sync it and close it.
//
// `request` is synchronous: while it waits for its response it keeps reading,
// dispatching notifications and answering server requests. That is what makes a
// one-shot client usable without a background thread.

#include "protocol.hpp"
#include "transport.hpp"

#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace dana::lsp {

    struct [[nodiscard]] client_options {
        transport_options         transport;
        std::filesystem::path     root;
        std::string               name                   = "dana";
        json                      initialization_options = json::object();
        json                      settings               = json::object();
        bool                      already_initialized    = false;
        std::chrono::milliseconds timeout{30'000};
        bool                      verbose = false;
    };

    class [[nodiscard]] client {
      public:
        static std::unique_ptr<client> connect(client_options const& opts, std::string& error);

        ~client();

        client(client const&)            = delete;
        client& operator=(client const&) = delete;
        client(client&&)                 = delete;
        client& operator=(client&&)      = delete;

        [[nodiscard]] bool initialize(std::string& error);

        [[nodiscard]] json request(std::string_view method, json params, std::string& error);
        [[nodiscard]] bool notify(std::string_view method, json params, std::string& error);

        [[nodiscard]] bool
        open_document(std::filesystem::path const& path, std::string_view language_id, std::string& error);
        [[nodiscard]] bool sync_document(std::filesystem::path const& path, std::string& error);
        [[nodiscard]] bool close_document(std::filesystem::path const& path);

        // Wait for `publishDiagnostics` for `path`, up to `timeout`. An empty
        // array is a valid answer (the server reported nothing).
        [[nodiscard]] bool wait_diagnostics(
          std::filesystem::path const& path,
          std::chrono::milliseconds    timeout,
          json&                        out,
          std::string&                 error);

        void shutdown();

        [[nodiscard]] json const&                  capabilities() const;
        [[nodiscard]] std::string const&           encoding() const;
        [[nodiscard]] std::filesystem::path const& root() const;
        [[nodiscard]] bool                         initialized() const;
        [[nodiscard]] bool                         alive() const;
        [[nodiscard]] int                          pid() const;
        [[nodiscard]] std::string const&           server_stderr() const;
        [[nodiscard]] std::string const&           log() const;

        [[nodiscard]] json const* diagnostics_for(std::filesystem::path const& path) const;

      private:
        client() = default;

        [[nodiscard]] bool send(json const& message, std::string& error);
        [[nodiscard]] bool read_next(json& out, std::chrono::milliseconds timeout, std::string& error);
        [[nodiscard]] json wait_for_response(std::int64_t id, std::string& error);
        [[nodiscard]] bool process(json const& message, std::string& error);
        [[nodiscard]] bool handle_server_request(json const& message, std::string& error);
        void               handle_notification(json const& message);

        struct document_state {
            int         version = 1;
            std::string text;
        };

        client_options                        m_options;
        std::unique_ptr<transport>            m_transport;
        message_decoder                       m_decoder;
        std::deque<json>                      m_inbox;
        std::int64_t                          m_next_id      = 0;
        bool                                  m_initialized  = false;
        json                                  m_capabilities = json::object();
        std::string                           m_encoding     = "utf-16";
        std::map<std::string, document_state> m_documents;
        std::map<std::string, json>           m_diagnostics;
        std::string                           m_log;
    };

} // namespace dana::lsp
