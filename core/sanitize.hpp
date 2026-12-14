#pragma once

#include <string>
#include <string_view>

// todo: don't need this namespace if we rename the class
namespace dana::sanitize {

    // Remove OSC escape sequences (terminal title/clipboard control) from `input`.
    std::string strip_osc(std::string_view input);

    // Replace personal data (paths, host names, addresses, identifiers) with the
    // stable placeholder tokens described by `kRedactionLegend`.
    std::string clean_privacy(std::string_view input);

    // The sanitize pipeline (strip_osc then clean_privacy) plus whether clean_privacy
    // actually rewrote anything.
    struct [[nodiscard]] result {
        std::string text;
        bool        redacted = false;
    };

    // Run the full pipeline (`strip_osc` then `clean_privacy`) and report whether
    // anything was redacted.
    result sanitize(std::string_view input);

    // One-line note the dispatcher prepends to the output when `redacted` is set, so
    // the model knows the placeholder tokens are redactions rather than the original
    // file/log text.
    inline constexpr std::string_view kRedactionLegend =
      "[prompt] Note: personal data below was redacted by the prompt pipeline — HOME, USER, HOSTNAME, IP_ADDRESS, "
      "MAC_ADDRESS, EMAIL_ADDRESS, PHONE_NUMBER and SSN are placeholders, not the original text.";

} // namespace dana::sanitize
