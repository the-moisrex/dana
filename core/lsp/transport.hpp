#pragma once

// A long-lived byte transport for an LSP session. Three kinds:
//   stdio       fork/exec a server and talk over its stdin/stdout
//   unix_socket connect to an already-running server's Unix socket
//   tcp         connect to an already-running server's TCP port
//
// The stdio transport also drains the child's stderr into a capped buffer, so a
// chatty server can never block on a full stderr pipe.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace dana::lsp {

    enum struct [[nodiscard]] io_status : std::uint8_t {
        ok,
        timeout,
        eof,
        error,
    };

    struct [[nodiscard]] transport_options {
        enum struct [[nodiscard]] kind : std::uint8_t {
            stdio,
            unix_socket,
            tcp,
        };

        kind                      type = kind::stdio;
        std::vector<std::string>  argv;
        std::string               socket_path;
        std::string               host;
        int                       port = 0;
        std::vector<std::string>  env;
        std::filesystem::path     cwd;
        std::chrono::milliseconds connect_timeout{10'000};
    };

    class [[nodiscard]] transport {
      public:
        static std::unique_ptr<transport> open(transport_options const& opts, std::string& error);

        ~transport();

        transport(transport const&)            = delete;
        transport& operator=(transport const&) = delete;
        transport(transport&&)                 = delete;
        transport& operator=(transport&&)      = delete;

        [[nodiscard]] io_status write(std::string_view data, std::chrono::milliseconds timeout, std::string& error);
        [[nodiscard]] io_status read(std::string& out, std::chrono::milliseconds timeout, std::string& error);

        void close();

        [[nodiscard]] bool alive() const;
        [[nodiscard]] int  pid() const;

        [[nodiscard]] std::string        take_stderr();
        [[nodiscard]] std::string const& stderr_text() const;

        transport() = default;

        // Adopt already-open descriptors. `in` is written, `out` is read, and
        // `err` (when >= 0) is drained into the stderr buffer.
        void adopt(int in, int out, int err, int pid, bool owns_process);

      private:
        int         m_in           = -1; // write end
        int         m_out          = -1; // read end
        int         m_err          = -1; // stderr read end (stdio only)
        int         m_pid          = -1;
        bool        m_owns_process = false;
        bool        m_closed       = false;
        std::string m_stderr;
    };

} // namespace dana::lsp
