// `patch`: apply a multi-file unified diff in one call.
//
// The model sends `{ "patchText": "..." }` in the standard unified-diff form
// (`--- a/path`, `+++ b/path`, `@@ -old,count +new,count @@`). Each file is
// applied independently and the whole call fails without touching disk if any
// hunk cannot be located, so a partial patch never leaves the tree half-edited.
//
// This is the multi-file companion to `edit`: it carries the `edit` permission
// action, so a project that allows `edit` allows `patch` too, and the same
// resource paths are what the policy sees.

#include "../runtime/basic_context.hpp"
#include "../runtime/catalog_context.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_descriptor.hpp"
#include "../runtime/tool_result.hpp"
#include "../toolkit/code_intel.hpp"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <nlohmann/json.hpp>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana {

    namespace {

        struct hunk {
            std::size_t              old_start = 0;
            std::size_t              old_count = 0;
            std::size_t              new_start = 0;
            std::size_t              new_count = 0;
            std::vector<std::string> lines; // context (' '), removal ('-'), addition ('+')
        };

        struct file_patch {
            std::string       old_path;
            std::string       new_path;
            std::vector<hunk> hunks;
        };

        std::vector<std::string> split_lines(std::string_view text) {
            std::vector<std::string> lines;
            std::size_t              start = 0;
            while (start <= text.size()) {
                auto const newline = text.find('\n', start);
                if (newline == std::string_view::npos) {
                    if (start < text.size()) {
                        lines.emplace_back(text.substr(start));
                    }
                    break;
                }
                lines.emplace_back(text.substr(start, newline - start));
                start = newline + 1;
            }
            return lines;
        }

        std::string strip_prefix(std::string path) {
            if (path.size() > 2 && (path.starts_with("a/") || path.starts_with("b/"))) {
                return path.substr(2);
            }
            return path;
        }

        // `@@ -a,b +c,d @@` (a missing count means 1). Returns false on junk.
        bool parse_hunk_header(std::string_view line, hunk& out) {
            auto const marker = line.find("@@");
            if (marker == std::string_view::npos) {
                return false;
            }
            std::string_view const body = line.substr(marker + 2);

            auto const parse_range = [](std::string_view text, std::size_t& start, std::size_t& count) -> bool {
                auto const comma = text.find(',');
                auto const first = text.substr(0, comma);
                if (first.empty()) {
                    return false;
                }
                try {
                    start = static_cast<std::size_t>(std::stoul(std::string{first}));
                    if (comma == std::string_view::npos) {
                        count = 1;
                        return true;
                    }
                    auto const second = text.substr(comma + 1);
                    if (second.empty()) {
                        return false;
                    }
                    count = static_cast<std::size_t>(std::stoul(std::string{second}));
                    return true;
                } catch (std::exception const&) {
                    return false;
                }
            };

            auto const minus = body.find('-');
            auto const plus  = body.find('+');
            if (minus == std::string_view::npos || plus == std::string_view::npos || plus < minus) {
                return false;
            }
            auto const old_text = body.substr(minus + 1, plus - minus - 1);
            auto const new_end  = body.find(' ', plus);
            auto const new_text =
              body.substr(plus + 1, new_end == std::string_view::npos ? std::string_view::npos : new_end - plus - 1);
            bool const old_ok = parse_range(old_text, out.old_start, out.old_count);
            bool const new_ok = parse_range(new_text, out.new_start, out.new_count);
            return old_ok && new_ok;
        }

        std::optional<std::string>
        parse_patch(std::string_view text, std::vector<file_patch>& out, std::string& error) {
            auto const  lines = split_lines(text);
            std::size_t index = 0;
            while (index < lines.size()) {
                std::string_view const line = lines[index];
                if (!line.starts_with("--- ")) {
                    ++index;
                    continue;
                }
                if (index + 1 >= lines.size() || !lines[index + 1].starts_with("+++ ")) {
                    error = "patch: a '---' header must be followed by a '+++' header\n";
                    return std::nullopt;
                }
                file_patch file;
                file.old_path  = strip_prefix(std::string{line.substr(4)});
                file.new_path  = strip_prefix(std::string{lines[index + 1].substr(4)});
                index         += 2;

                while (index < lines.size() && !lines[index].starts_with("--- ")) {
                    if (!lines[index].starts_with("@@")) {
                        // Blank lines between hunks are tolerated; anything else
                        // is a malformed patch.
                        if (lines[index].empty()) {
                            ++index;
                            continue;
                        }
                        error = "patch: expected a hunk header, got '" + lines[index] + "'\n";
                        return std::nullopt;
                    }
                    hunk current;
                    if (!parse_hunk_header(lines[index], current)) {
                        error = "patch: malformed hunk header '" + lines[index] + "'\n";
                        return std::nullopt;
                    }
                    ++index;
                    while (index < lines.size() && !lines[index].starts_with("@@") && !lines[index].starts_with("--- "))
                    {
                        std::string_view const body = lines[index];
                        if (!body.empty() && (body.front() == ' ' || body.front() == '-' || body.front() == '+')) {
                            current.lines.emplace_back(body);
                        } else if (body == "\\ No newline at end of file") {
                            // Handled by the writer; nothing to store.
                        } else if (body.empty()) {
                            current.lines.emplace_back(" ");
                        } else {
                            error = "patch: unexpected hunk line '" + std::string{body} + "'\n";
                            return std::nullopt;
                        }
                        ++index;
                    }
                    file.hunks.push_back(std::move(current));
                }
                if (file.hunks.empty()) {
                    error = "patch: '" + file.new_path + "' has no hunks\n";
                    return std::nullopt;
                }
                out.push_back(std::move(file));
            }
            if (out.empty()) {
                error = "patch: no file headers found\n";
                return std::nullopt;
            }
            return std::string{};
        }

        bool read_file(std::string const&        path,
                       std::vector<std::string>& lines,
                       bool&                     trailing_newline,
                       bool&                     exists,
                       std::string&              content) {
            std::ifstream input(path, std::ios::binary);
            exists = input.good();
            if (!exists) {
                return true;
            }
            content.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
            trailing_newline = !content.empty() && content.back() == '\n';
            lines            = split_lines(content);
            if (trailing_newline && !lines.empty() && lines.back().empty()) {
                lines.pop_back();
            }
            return true;
        }

        std::string render_lines(std::vector<std::string> const& lines, bool trailing_newline) {
            std::string content;
            for (std::size_t index = 0; index < lines.size(); ++index) {
                content += lines[index];
                if (index + 1 < lines.size() || trailing_newline) {
                    content += '\n';
                }
            }
            return content;
        }

        bool write_file(std::string const& path, std::vector<std::string> const& lines, bool trailing_newline) {
            std::error_code error;
            if (auto const parent = std::filesystem::path(path).parent_path(); !parent.empty()) {
                std::filesystem::create_directories(parent, error);
            }
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            if (!out.good()) {
                return false;
            }
            out << render_lines(lines, trailing_newline);
            return out.good();
        }

        // The lines a hunk removes (context + removals) in order.
        struct hunk_lines {
            std::vector<std::string> old_lines;
            std::vector<std::string> new_lines;
        };

        hunk_lines expand(hunk const& target) {
            hunk_lines out;
            for (auto const& line : target.lines) {
                // Entries keep their marker: ' ' context, '-' removal, '+' addition.
                if (line.starts_with('-')) {
                    out.old_lines.push_back(line.substr(1));
                } else if (line.starts_with('+')) {
                    out.new_lines.push_back(line.substr(1));
                } else {
                    out.old_lines.push_back(line.substr(1));
                    out.new_lines.push_back(line.substr(1));
                }
            }
            return out;
        }

        bool apply_hunk(std::vector<std::string>& lines, hunk const& target, std::string& error) {
            auto const expanded = expand(target);
            if (expanded.old_lines.empty()) {
                // Pure insertion with no context: append at the requested line.
                auto const position =
                  std::min(target.old_start == 0 ? lines.size() : target.old_start - 1, lines.size());
                lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(position),
                             expanded.new_lines.begin(),
                             expanded.new_lines.end());
                return true;
            }

            auto const matches_at = [&](std::size_t position) {
                if (position + expanded.old_lines.size() > lines.size()) {
                    return false;
                }
                return std::equal(expanded.old_lines.begin(),
                                  expanded.old_lines.end(),
                                  lines.begin() + static_cast<std::ptrdiff_t>(position));
            };

            std::size_t       found = lines.size();
            std::size_t const guess = target.old_start == 0 ? 0 : target.old_start - 1;
            if (guess <= lines.size() && matches_at(guess)) {
                found = guess;
            } else {
                // Fall back to a nearby search, then the whole file. A patch
                // generated against a slightly shifted file still applies.
                for (std::size_t delta = 1; delta <= lines.size(); ++delta) {
                    if (guess >= delta && matches_at(guess - delta)) {
                        found = guess - delta;
                        break;
                    }
                    if (guess + delta <= lines.size() && matches_at(guess + delta)) {
                        found = guess + delta;
                        break;
                    }
                }
                if (found == lines.size()) {
                    error = "patch: could not locate a hunk near line " + std::to_string(target.old_start) + "\n";
                    return false;
                }
            }

            lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(found),
                        lines.begin() + static_cast<std::ptrdiff_t>(found + expanded.old_lines.size()));
            lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(found),
                         expanded.new_lines.begin(),
                         expanded.new_lines.end());
            return true;
        }

        tool_result fail(tool_call::call const& call, tool_status kind, std::string message) {
            tool_result out;
            out.call_id       = call.id;
            out.name          = call.name;
            out.status        = kind;
            out.error_message = std::move(message);
            out.content       = out.error_message;
            return out;
        }

        tool_result execute_patch(tool_call::call const& call, catalog_context const& /*ctx*/) {
            if (!call.input.is_object()) {
                return fail(call, tool_status::invalid_arguments, "patch: input must be an object\n");
            }
            auto const text = call.input.find("patchText");
            if (text == call.input.end() || !text->is_string() || text->get<std::string>().empty()) {
                return fail(call, tool_status::invalid_arguments, "patch: `patchText` must be a non-empty string\n");
            }

            bool allow_syntax_errors = false;
            if (auto const allow = call.input.find("allowSyntaxErrors"); allow != call.input.end()) {
                if (!allow->is_boolean()) {
                    return fail(call, tool_status::invalid_arguments, "patch: `allowSyntaxErrors` must be a boolean\n");
                }
                allow_syntax_errors = allow->get<bool>();
            }

            std::vector<file_patch> files;
            std::string             error;
            if (!parse_patch(text->get_ref<std::string const&>(), files, error)) {
                return fail(call, tool_status::invalid_arguments, std::move(error));
            }

            // Stage every file in memory first; only write once all hunks apply.
            struct staged {
                std::string              path;
                std::vector<std::string> lines;
                std::string              original_content;
                std::string              new_content;
                bool                     trailing_newline = true;
                bool                     existed          = false;
            };

            std::vector<staged> staged_files;
            staged_files.reserve(files.size());

            for (auto const& file : files) {
                bool const        new_file = file.old_path == "/dev/null" || file.old_path.empty();
                std::string const path     = file.new_path;
                if (path == "/dev/null" || path.empty()) {
                    return fail(call, tool_status::invalid_arguments, "patch: a file header has no target path\n");
                }

                staged current;
                current.path = path;
                bool exists  = false;
                if (!read_file(path, current.lines, current.trailing_newline, exists, current.original_content)) {
                    return fail(call, tool_status::internal_error, "patch: could not read " + path + "\n");
                }
                current.existed = exists;
                if (new_file && exists) {
                    return fail(call, tool_status::invalid_arguments, "patch: " + path + " already exists\n");
                }
                if (!new_file && !exists) {
                    return fail(call, tool_status::invalid_arguments, "patch: " + path + " does not exist\n");
                }
                for (auto const& target : file.hunks) {
                    if (!apply_hunk(current.lines, target, error)) {
                        return fail(call, tool_status::invalid_arguments, std::move(error));
                    }
                }
                current.new_content = render_lines(current.lines, current.trailing_newline);
                staged_files.push_back(std::move(current));
            }

            if (!allow_syntax_errors) {
                std::string message;
                for (auto const& file : staged_files) {
                    auto const errors =
                      toolkit::introduced_syntax_errors(file.path, file.original_content, file.new_content);
                    if (errors.empty()) {
                        continue;
                    }
                    message += file.path;
                    message += ":\n";
                    message += toolkit::format_syntax_diagnostics(errors);
                }
                if (!message.empty()) {
                    return fail(call,
                                tool_status::invalid_arguments,
                                "patch: syntax error(s) introduced:\n" + message +
                                  "Set `allowSyntaxErrors` to true to apply anyway.\n");
                }
            }

            std::string summary;
            for (auto const& file : staged_files) {
                if (!write_file(file.path, file.lines, file.trailing_newline)) {
                    return fail(call, tool_status::internal_error, "patch: could not write " + file.path + "\n");
                }
                summary += (file.existed ? "updated " : "created ");
                summary += file.path;
                summary += '\n';
            }

            tool_result out;
            out.call_id = call.id;
            out.name    = call.name;
            out.content = std::move(summary);
            return out;
        }

        constexpr std::string_view prompt =
          "patch is a tool: pass a JSON `patchText` unified diff through the tool-call interface.\n";


    } // namespace

    // NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp)
    DANA_TOOL({
      .name              = "patch",
      .summary           = "Apply a multi-file unified diff in one call.",
      .tool_summary      = "Apply a multi-file unified diff in one call.",
      .step_fn           = prompt | dana::as_prompt,
      .role              = chain_role::sink,
      .permission_action = "edit",
      .edits_files       = true,
      .remote_input_schema_json =
        R"({"type":"object","properties":{"patchText":{"type":"string","description":"A unified diff with ---/+++ file headers and @@ hunks."},"allowSyntaxErrors":{"type":"boolean","description":"Apply the patch even when it introduces syntax errors."}},"required":["patchText"],"additionalProperties":false})",
      .remote_exec_fn = &execute_patch,
      .category       = dana::tool_category::code,
      .required       = access::write,
    });

} // namespace dana
