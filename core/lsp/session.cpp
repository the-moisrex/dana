#include "session.hpp"

#include <string>
#include <utility>

namespace dana::lsp {

    std::unique_ptr<client> open_client(session_options const& opts, std::string& error) {
        client_options options;
        options.root                   = opts.root;
        options.initialization_options = opts.server.initialization_options;
        options.settings               = opts.server.settings;
        options.already_initialized    = opts.server.initialized;
        options.timeout                = opts.timeout;
        options.verbose                = opts.verbose;

        if (opts.server.transport == "unix" || opts.server.transport == "unix_socket") {
            options.transport.type        = transport_options::kind::unix_socket;
            options.transport.socket_path = opts.server.socket_path;
        } else if (opts.server.transport == "tcp") {
            options.transport.type = transport_options::kind::tcp;
            options.transport.host = opts.server.host;
            options.transport.port = opts.server.port;
        } else {
            options.transport.type = transport_options::kind::stdio;
            options.transport.argv = opts.server.command;
            options.transport.env  = opts.server.env;
            options.transport.cwd  = opts.root;
        }

        auto c = client::connect(options, error);
        if (!c) {
            return nullptr;
        }
        if (!c->initialize(error)) {
            return nullptr;
        }
        return c;
    }

} // namespace dana::lsp
