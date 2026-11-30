#pragma once

// file:// URI conversion for LSP. Paths are made absolute before encoding;
// percent-encoding keeps the URI unambiguous for spaces, '#', '%' and friends.

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace dana::lsp {

    [[nodiscard]] std::string percent_encode(std::string_view text);
    [[nodiscard]] std::string percent_decode(std::string_view text);

    [[nodiscard]] std::string                          path_to_uri(std::filesystem::path const& path);
    [[nodiscard]] std::optional<std::filesystem::path> uri_to_path(std::string_view uri);

} // namespace dana::lsp
