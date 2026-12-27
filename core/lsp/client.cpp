#include "client.hpp"

#include "uri.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::lsp {

    namespace {

        [[nodiscard]] std::string read_text(std::filesystem::path const& path) {
            std::ifstream file(path, std::ios::binary);
            if (!file) {
                return {};
            }
            return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        }

        [[nodiscard]] std::chrono::milliseconds remaining_until(std::chrono::steady_clock::time_point deadline) {
            auto const remaining =
              std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
            return remaining.count() > 0 ? remaining : std::chrono::milliseconds{0};
        }

        [[nodiscard]] bool is_timeout(std::string_view error) {
            return error.contains("timed out");
        }

        [[nodiscard]] json client_capabilities() {
            return json{
              {
               "workspace", {
                  {"workspaceFolders", true},
                  {"configuration", true},
                  {"applyEdit", false},
                  {"symbol", {{"dynamicRegistration", false}}},
                }, },
              {
               "textDocument", {
                  {"synchronization", {{"dynamicRegistration", false}, {"willSave", false}, {"didSave", false}}},
                  {"definition", {{"dynamicRegistration", false}, {"linkSupport", true}}},
                  {"references", {{"dynamicRegistration", false}}},
                  {"rename", {{"dynamicRegistration", false}, {"prepareSupport", false}}},
                  {
                    "hover",
                    {
                      {"dynamicRegistration", false},
                      {
                        "contentFormat",
                        json::array({
                          "markdown",
                          "plaintext",
                        }),
                      },
                    },
                  },
                  {
                    "documentSymbol",
                    {
                      {"dynamicRegistration", false},
                      {"hierarchicalDocumentSymbolSupport", true},
                      {
                        "symbolKind",
                        {
                          {
                            "valueSet",
                            json::array({
                              1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13,
                              14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26,
                            }),
                          },
                        },
                      },
                    },
                  },
                  {"publishDiagnostics", {{"relatedInformation", true}, {"versionSupport", true}}},
                  {"diagnostic", {{"dynamicRegistration", false}, {"relatedDocumentSupport", false}}},
                }, },
              {
               "general", {
                  {"positionEncodings", json::array({"utf-8", "utf-16"})},
                }, },
              {"window", {{"workDoneProgress", true}}},
            };
        }

    } // namespace

    std::unique_ptr<client> client::connect(client_options const& opts, std::string& error) {
        auto transport = transport::open(opts.transport, error);
        if (!transport) {
            return nullptr;
        }
        auto result         = std::unique_ptr<client>(new client());
        result->m_options   = opts;
        result->m_transport = std::move(transport);
        return result;
    }

    client::~client() {
        try {
            shutdown();
        } catch (...) { // NOLINT(bugprone-empty-catch) — a destructor never throws
        }
    }

    bool client::initialize(std::string& error) {
        if (m_initialized) {
            return true;
        }
        if (m_options.already_initialized) {
            m_initialized = true;
            return true;
        }

        json workspace_folders = json::array();
        if (!m_options.root.empty()) {
            workspace_folders.push_back({
              { "uri",        path_to_uri(m_options.root)},
              {"name", m_options.root.filename().string()},
            });
        }

        json params{
          {            "processId",                                                                    nullptr},
          {           "clientInfo",                               {{"name", m_options.name}, {"version", "1"}}},
          {              "rootUri", m_options.root.empty() ? json(nullptr) : json(path_to_uri(m_options.root))},
          {             "rootPath",     m_options.root.empty() ? json(nullptr) : json(m_options.root.string())},
          {         "capabilities",                                                      client_capabilities()},
          {"initializationOptions",                                           m_options.initialization_options},
          {     "workspaceFolders",                                                          workspace_folders},
          {                "trace",                                                                      "off"},
        };

        auto result = request("initialize", std::move(params), error);
        if (!error.empty()) {
            return false;
        }
        m_capabilities = result.value("capabilities", json::object());

        if (m_capabilities.contains("general") && m_capabilities.at("general").contains("positionEncodings") &&
            m_capabilities.at("general").at("positionEncodings").is_array())
        {
            auto const& encodings = m_capabilities.at("general").at("positionEncodings");
            if (std::ranges::find(encodings, json("utf-8")) != encodings.end()) {
                m_encoding = "utf-8";
            } else if (std::ranges::find(encodings, json("utf-16")) != encodings.end()) {
                m_encoding = "utf-16";
            }
        }

        if (!notify("initialized", json::object(), error)) {
            return false;
        }
        if (m_options.settings.is_object() && !m_options.settings.empty()) {
            std::string ignored;
            (void) notify("workspace/didChangeConfiguration",
                          {
                            {"settings", m_options.settings},
            },
                          ignored);
        }
        m_initialized = true;
        return true;
    }

    json client::request(std::string_view method, json params, std::string& error) {
        if (!m_transport) {
            error = "lsp: no transport";
            return json{};
        }
        auto const id  = ++m_next_id;
        auto const msg = make_request(id, method, std::move(params));
        if (!send(msg, error)) {
            return json{};
        }
        return wait_for_response(id, error);
    }

    bool client::notify(std::string_view method, json params, std::string& error) {
        return send(make_notification(method, std::move(params)), error);
    }

    bool client::send(json const& message, std::string& error) {
        if (!m_transport) {
            error = "lsp: no transport";
            return false;
        }
        auto const encoded = encode_message(message);
        auto const status  = m_transport->write(encoded, m_options.timeout, error);
        if (status == io_status::ok) {
            return true;
        }
        if (status == io_status::timeout) {
            error = "lsp: timed out writing to the language server";
        }
        return false;
    }

    bool client::read_next(json& out, std::chrono::milliseconds timeout, std::string& error) {
        if (!m_inbox.empty()) {
            out = std::move(m_inbox.front());
            m_inbox.pop_front();
            return true;
        }

        auto const deadline = std::chrono::steady_clock::now() + timeout;
        for (;;) {
            if (auto message = m_decoder.next()) {
                out = std::move(*message);
                return true;
            }
            if (m_decoder.failed()) {
                error = m_decoder.error();
                return false;
            }

            auto const remaining = remaining_until(deadline);
            if (remaining.count() <= 0) {
                error = "lsp: timed out waiting for the language server";
                return false;
            }

            std::string chunk;
            auto const  status = m_transport->read(chunk, remaining, error);
            if (status == io_status::ok) {
                m_decoder.feed(chunk);
                continue;
            }
            if (status == io_status::timeout) {
                error = "lsp: timed out waiting for the language server";
                return false;
            }
            if (status == io_status::eof) {
                error = "lsp: the language server closed the connection";
                return false;
            }
            return false;
        }
    }

    json client::wait_for_response(std::int64_t id, std::string& error) {
        for (;;) {
            json message;
            if (!read_next(message, m_options.timeout, error)) {
                return json{};
            }

            if (message.contains("method")) {
                if (!process(message, error)) {
                    return json{};
                }
                continue;
            }

            if (!message.contains("id")) {
                continue;
            }
            auto const& message_id = message.at("id");
            if (!message_id.is_number_integer() || message_id.get<std::int64_t>() != id) {
                m_inbox.push_back(std::move(message));
                continue;
            }
            if (message.contains("error")) {
                auto const& detail = message.at("error");
                std::string text   = "lsp: request failed";
                if (detail.is_object()) {
                    if (detail.contains("message") && detail.at("message").is_string()) {
                        text = detail.at("message").get<std::string>();
                    }
                    if (detail.contains("code") && detail.at("code").is_number_integer()) {
                        text = std::format("lsp: {} (code {})", text, detail.at("code").get<int>());
                    }
                }
                error = text;
                return json{};
            }
            return message.value("result", json{});
        }
    }

    bool client::process(json const& message, std::string& error) {
        if (!message.contains("method")) {
            // A response to a request we are not waiting for; ignore it rather
            // than mistaking it for a server request.
            return true;
        }
        if (message.contains("id") && message.at("id").is_number_integer()) {
            return handle_server_request(message, error);
        }
        handle_notification(message);
        return true;
    }

    bool client::handle_server_request(json const& message, std::string& error) {
        auto const method = message.at("method").get<std::string>();
        auto const id     = message.at("id").get<std::int64_t>();
        json       result = nullptr;

        if (method == "workspace/configuration") {
            result            = json::array();
            auto const params = message.value("params", json::object());
            auto const items  = params.value("items", json::array());
            auto const count  = items.is_array() ? items.size() : std::size_t{0};
            for (std::size_t i = 0; i < count; ++i) {
                result.push_back(m_options.settings);
            }
        } else if (method == "workspace/workspaceFolders") {
            result = json::array();
            if (!m_options.root.empty()) {
                result.push_back({
                  { "uri",        path_to_uri(m_options.root)},
                  {"name", m_options.root.filename().string()},
                });
            }
        } else if (method == "workspace/applyEdit") {
            result = {
              {      "applied",                       false},
              {"failureReason", "dana applies edits itself"},
            };
        } else if (method == "window/workDoneProgress/create" || method == "window/showMessageRequest" ||
                   method == "client/registerCapability" || method == "client/unregisterCapability" ||
                   method == "workspace/codeLens/refresh" || method == "workspace/semanticTokens/refresh" ||
                   method == "workspace/inlayHint/refresh" || method == "workspace/diagnostic/refresh")
        {
            result = nullptr;
        }

        return send(make_response(id, std::move(result)), error);
    }

    void client::handle_notification(json const& message) {
        auto const method = message.value("method", std::string{});
        auto const params = message.value("params", json::object());

        if (method == "textDocument/publishDiagnostics") {
            if (params.contains("uri") && params.at("uri").is_string()) {
                m_diagnostics[params.at("uri").get<std::string>()] = params.value("diagnostics", json::array());
            }
            return;
        }
        if ((method == "window/logMessage" || method == "$/logTrace") &&
            (m_options.verbose && params.contains("message") && params.at("message").is_string()))
        {
            m_log += params.at("message").get<std::string>();
            m_log += '\n';
        }
    }

    bool client::open_document(std::filesystem::path const& path, std::string_view language_id, std::string& error) {
        auto const uri = path_to_uri(path);
        auto const it  = m_documents.find(uri);
        if (it != m_documents.end()) {
            return sync_document(path, error);
        }

        auto const text   = read_text(path);
        json       params = {
          {
           "textDocument", {
              {"uri", uri},
              {"languageId", language_id},
              {"version", 1},
              {"text", text},
            }, },
        };
        if (!notify("textDocument/didOpen", std::move(params), error)) {
            return false;
        }
        m_documents[uri] = document_state{.version = 1, .text = text};
        return true;
    }

    bool client::sync_document(std::filesystem::path const& path, std::string& error) {
        auto const uri = path_to_uri(path);
        auto const it  = m_documents.find(uri);
        if (it == m_documents.end()) {
            return true;
        }

        auto text = read_text(path);
        if (text == it->second.text) {
            return true;
        }

        ++it->second.version;
        it->second.text = text;
        // The old diagnostics describe the previous revision; drop them so a
        // `lsp.diagnostics` call waits for the fresh publish.
        m_diagnostics.erase(uri);
        json params{
          {  "textDocument", {{"uri", uri}, {"version", it->second.version}}},
          {"contentChanges",                 json::array({{{"text", text}}})},
        };
        return notify("textDocument/didChange", std::move(params), error);
    }

    bool client::close_document(std::filesystem::path const& path) {
        auto const uri = path_to_uri(path);
        auto const it  = m_documents.find(uri);
        if (it == m_documents.end()) {
            return true;
        }
        std::string error;
        (void) notify("textDocument/didClose",
                      {
                        {"textDocument", {{"uri", uri}}},
        },
                      error);
        m_documents.erase(it);
        return true;
    }

    bool client::wait_diagnostics(
      std::filesystem::path const& path,
      std::chrono::milliseconds    timeout,
      json&                        out,
      std::string&                 error) {
        auto const uri      = path_to_uri(path);
        auto const deadline = std::chrono::steady_clock::now() + timeout;

        for (;;) {
            if (auto const it = m_diagnostics.find(uri); it != m_diagnostics.end()) {
                out = it->second;
                return true;
            }
            auto const remaining = remaining_until(deadline);
            if (remaining.count() <= 0) {
                out = json::array();
                return true;
            }

            json        message;
            std::string read_error;
            if (!read_next(message, remaining, read_error)) {
                if (is_timeout(read_error)) {
                    out = json::array();
                    return true;
                }
                error = read_error;
                return false;
            }
            if (!process(message, error)) {
                return false;
            }
        }
    }

    void client::shutdown() {
        if (!m_transport) {
            return;
        }
        if (m_initialized && !m_options.already_initialized) {
            std::string ignored;
            (void) request("shutdown", json::object(), ignored);
            (void) notify("exit", json::object(), ignored);
        }
        m_transport->close();
        m_initialized = false;
    }

    json const& client::capabilities() const {
        return m_capabilities;
    }

    std::string const& client::encoding() const {
        return m_encoding;
    }

    std::filesystem::path const& client::root() const {
        return m_options.root;
    }

    bool client::initialized() const {
        return m_initialized;
    }

    bool client::alive() const {
        return m_transport && m_transport->alive();
    }

    int client::pid() const {
        return m_transport ? m_transport->pid() : -1;
    }

    std::string const& client::server_stderr() const {
        static std::string const empty;
        return m_transport ? m_transport->stderr_text() : empty;
    }

    std::string const& client::log() const {
        return m_log;
    }

    json const* client::diagnostics_for(std::filesystem::path const& path) const {
        auto const it = m_diagnostics.find(path_to_uri(path));
        return it == m_diagnostics.end() ? nullptr : &it->second;
    }

} // namespace dana::lsp
