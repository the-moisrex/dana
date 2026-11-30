#pragma once

// The reusable LSP broker. One process per (root, server) owns a single language
// server and answers line-delimited JSON requests over a Unix socket, so a later
// `prompt lsp.*` invocation reuses the same server and its warm index.
//
// `prompt --lsp-broker ...` enters this mode before the dispatcher starts.

namespace dana::lsp {

    [[nodiscard]] int run_broker(int argc, char** argv);

} // namespace dana::lsp
