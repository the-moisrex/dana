#include "terminal.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <fcntl.h>
#include <format>
#include <string>
#include <string_view>
#include <unistd.h>
#include <cstdint>

namespace dana::terminal {

    namespace {

        std::string env_value(char const* name) {
            char const* raw = std::getenv(name);
            return raw == nullptr ? std::string{} : std::string(raw);
        }

        std::int64_t sid_from_env() {
            std::string const raw = env_value("PROMPT_TERMINAL_SID");
            if (raw.empty()) {
                return 0;
            }
            try {
                return std::stoll(raw);
            } catch (...) { // NOLINT(bugprone-empty-catch) — a bad override falls back to the system value
                return 0;
            }
        }

        // The controlling terminal, if the process has one. `/dev/tty` is authoritative
        // even when stdin/stdout are pipes (the history recorder also runs in forked
        // children whose stdio is redirected), so it is tried first; the standard file
        // descriptors are the fallback for setups where `/dev/tty` is unavailable but
        // one of them is still a terminal.
        std::string controlling_tty() {
            auto name_of = [](int fd) {
                std::array<char, 256> buffer{};
                if (::ttyname_r(fd, buffer.data(), buffer.size()) != 0) {
                    return std::string{};
                }
                return std::string(buffer.data());
            };
            int const fd = ::open("/dev/tty", O_RDONLY | O_CLOEXEC | O_NOCTTY);
            if (fd >= 0) {
                std::string const tty = name_of(fd);
                ::close(fd);
                if (!tty.empty()) {
                    return tty;
                }
            }
            for (int const candidate : std::array{STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO}) {
                if (auto tty = name_of(candidate); !tty.empty()) {
                    return tty;
                }
            }
            return {};
        }

    } // namespace

    id current() {
        id value;
        value.key = env_value("PROMPT_TERMINAL_KEY");
        if (!value.key.empty()) {
            return value;
        }

        value.sid = sid_from_env();
        if (value.sid == 0) {
            value.sid = static_cast<std::int64_t>(::getsid(0));
        }
        value.sid = std::max<std::int64_t>(value.sid, 0LL);

        value.tty = env_value("PROMPT_TERMINAL_TTY");
        if (value.tty.empty()) {
            value.tty = controlling_tty();
        }
        return value;
    }

    bool same(id const& lhs, id const& rhs) {
        if (lhs.empty() || rhs.empty()) {
            return false;
        }
        // An opaque key replaces the system identity: both sides must carry the
        // same one (a half-set key is not comparable to a system identity).
        if (!lhs.key.empty() || !rhs.key.empty()) {
            return !lhs.key.empty() && lhs.key == rhs.key;
        }
        if (lhs.sid != 0 && rhs.sid != 0) {
            if (lhs.sid != rhs.sid) {
                return false;
            }
            // A recycled session id must not resurrect another terminal's runs:
            // when both sides know their tty, it has to agree too.
            return lhs.tty.empty() || rhs.tty.empty() || lhs.tty == rhs.tty;
        }
        // No session id on one side (an older run, an odd sandbox): the tty is all
        // that is left.
        if (!lhs.tty.empty() && !rhs.tty.empty()) {
            return lhs.tty == rhs.tty;
        }
        return false;
    }

    std::string describe(id const& value) {
        if (!value.key.empty()) {
            return std::format("session {}", value.key);
        }
        std::string out;
        if (value.sid != 0) {
            out = std::format("sid {}", value.sid);
        }
        if (!value.tty.empty()) {
            if (!out.empty()) {
                out += " on ";
            }
            out += value.tty;
        }
        return out.empty() ? "unknown" : out;
    }

    namespace {

        // Keep the name shell- and path-safe, and identical to `state._slug` in
        // `bin/ai/state.py`: ASCII alphanumerics plus `.`, `_` and `-` survive, every
        // other byte becomes `-`, and the result is capped so a long override cannot
        // create an unusable path.
        std::string slug(std::string_view raw) {
            constexpr std::size_t max_length = 120;
            std::string           out;
            out.reserve(std::min(raw.size(), max_length));
            for (char const ch : raw) {
                if (out.size() >= max_length) {
                    break;
                }
                auto const c    = static_cast<std::uint8_t>(ch);
                bool const safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                                  c == '.' || c == '_' || c == '-';
                out.push_back(safe ? ch : '-');
            }
            return out.empty() ? std::string{"unknown"} : out;
        }

    } // namespace

    std::string scope(id const& value) {
        std::string raw;
        if (!value.key.empty()) {
            raw = "key-" + value.key;
        } else {
            if (value.sid != 0) {
                raw = std::format("sid-{}", value.sid);
            }
            if (!value.tty.empty()) {
                if (!raw.empty()) {
                    raw += '_';
                }
                raw += "tty-";
                raw += value.tty;
            }
        }
        return slug(raw);
    }

} // namespace dana::terminal
