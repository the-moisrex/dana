#include "tool_runner.hpp"

#include "../core/strings.hpp"
#include "../runtime/alias.hpp"
#include "../runtime/ask_bridge.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/tool_call.hpp"
#include "bridge.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::agents {

    namespace {

        std::string file_stamp(std::string const& path) {
            std::error_code err;
            auto const      size = std::filesystem::file_size(path, err);
            if (err) [[unlikely]] {
                return {};
            }
            auto const mtime = std::filesystem::last_write_time(path, err);
            if (err) [[unlikely]] {
                return {};
            }
            return std::to_string(size) + ":" + std::to_string(mtime.time_since_epoch().count());
        }

        // todo: move this to `core/fs`
        std::string path_key(std::string_view const path) {
            std::error_code err;
            auto const      canonical = std::filesystem::weakly_canonical(path, err);
            return err ? std::string(path) : canonical.string();
        }

        std::vector<std::string> input_strings(nlohmann::json const& input, std::string_view key) {
            std::vector<std::string> values;
            auto const               it = input.find(std::string(key));
            if (it == input.end()) {
                return values;
            }
            if (it->is_string()) {
                values.push_back(it->get<std::string>());
            } else if (it->is_array()) {
                for (auto const& item : *it) {
                    if (item.is_string()) {
                        values.push_back(item.get<std::string>());
                    }
                }
            }
            return values;
        }

        // todo: move this into `cpp` directory
        // todo: duplicate code exists in the repo
        bool is_cpp_source(std::string_view const path) noexcept {
            auto const dot = path.rfind('.');
            if (dot == std::string_view::npos) {
                return false;
            }
            std::string_view const ext                                 = path.substr(dot);
            // The source extensions the script hands to `git grep`.
            constexpr std::array<std::string_view, 10> kFileExtensions = {
              ".c",
              ".cc",
              ".cpp",
              ".cxx",
              ".c++",
              ".h",
              ".hh",
              ".hpp",
              ".hxx",
              ".ixx",
            };

            return std::ranges::any_of(kFileExtensions, [=](std::string_view const candidate) noexcept {
                return ext == candidate;
            });
        }

        std::vector<std::string> edited_source_files(tool_batch_result const& outcome) {
            std::vector<std::string> files;
            for (auto const& call : outcome.calls) {
                if (call.name != "edit" && call.name != "write" && call.name != "nolint") {
                    continue;
                }
                std::string path;
                for (char const* key : {"path", "file"}) {
                    auto const it = call.input.find(key);
                    if (it != call.input.end() && it->is_string()) {
                        path = it->get<std::string>();
                        break;
                    }
                }
                if (!path.empty() && is_cpp_source(path) && std::ranges::find(files, path) == files.end()) {
                    files.push_back(path);
                }
            }
            return files;
        }

        // Instruction files discovered on demand. The names mirror the initial
        // discovery in `prompts/agents.cpp`; the `.opencode/*.md` files are only
        // injected up front.
        constexpr std::array<std::string_view, 7> kInstructionNames = {
          "AGENTS.md",
          "CLAUDE.md",
          "COPILOT.md",
          ".cursorrules",
          ".github/copilot-instructions.md",
          "CONVENTIONS.md",
          "ARCHITECTURE.md",
        };

        std::string canonical_key(std::filesystem::path const& path) {
            std::error_code ec;
            auto const      canonical = std::filesystem::weakly_canonical(path, ec);
            return ec ? path.string() : canonical.string();
        }

        // True when `dir` is `root` or a descendant of it. Comparing path
        // components avoids the `/repo2` vs `/repo` prefix trap.
        bool is_under(std::filesystem::path const& dir, std::filesystem::path const& root) {
            auto const relative = dir.lexically_relative(root);
            if (relative.empty()) {
                return false;
            }
            auto const first = relative.begin();
            return first == relative.end() || *first != "..";
        }

        // The directories from `dir` up to `root`, nearest first. Empty when
        // `dir` is not under `root`.
        std::vector<std::filesystem::path> upward_chain(std::filesystem::path dir, std::filesystem::path const& root) {
            std::vector<std::filesystem::path> chain;
            if (root.empty() || !is_under(dir, root)) {
                return chain;
            }
            while (!dir.empty()) {
                chain.push_back(dir);
                if (dir == root) {
                    break;
                }
                auto const parent = dir.parent_path();
                if (parent == dir) {
                    break;
                }
                dir = parent;
            }
            return chain;
        }

        std::string read_instruction(std::filesystem::path const& path) {
            std::ifstream in(path, std::ios::binary);
            if (!in.good()) {
                return {};
            }
            std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            std::string out  = "\nFile: ";
            out             += path.filename().string();
            out             += "\n```text\n";
            out             += body;
            if (!out.ends_with('\n')) {
                out += '\n';
            }
            out += "```\n";
            return out;
        }

        std::string clang_tidy_recheck(view const&                           v,
                                       std::vector<std::string> const&       files,
                                       std::vector<diagnostics::diagnostic>& baseline) {
            text::string_views const args(files);
            std::string              output;
            try {
                output = run_sub_prompt(v, "clang-tidy", args, std::nullopt, nullptr, false).out;
            } catch (std::exception const& failure) {
                return "### Tool: clang-tidy (recheck)\nclang-tidy could not run: " + std::string(failure.what()) +
                       "\n";
            }
            if (output.find("command not found") != std::string::npos ||
                output.find("Error while processing") != std::string::npos)
            {
                return {};
            }

            auto const parsed = diagnostics::parse(output);
            auto const now    = diagnostics::filter_to_targets(parsed.diagnostics, files);
            auto const before = diagnostics::filter_to_targets(baseline, files);
            auto const change = diagnostics::diff(before, now);

            std::erase_if(baseline, [&](diagnostics::diagnostic const& d) {
                return diagnostics::matches_targets(d.path, files);
            });
            baseline.insert(baseline.end(), now.begin(), now.end());

            return "### Tool: clang-tidy (recheck)\n" + diagnostics::format_change(change);
        }

    } // namespace

    tool_runner::tool_runner(
      view const&             chain,
      alias::table const&     aliases,
      agent_config const&     config,
      agent_display const&    display,
      permission_gate         permission,
      catalog_snapshot const* snapshot)
      : chain_(&chain),
        aliases_(&aliases),
        config_(&config),
        display_(&display),
        permission_(std::move(permission)),
        snapshot_(snapshot),
        tidy_active_(prior_of(chain).get(keys::clang_tidy).has_value()) {
        if (auto const blob = prior_of(chain).get(keys::clang_tidy_baseline)) {
            tidy_baseline_ = diagnostics::parse(*blob).diagnostics;
        }
        // The initial system prompt already carries the instruction files from
        // the working directory up to the repository root; remember them so a
        // later `read` does not inject the same file again.
        for (auto const& dir : upward_chain(env_of(chain).working_dir, env_of(chain).git_root)) {
            for (auto const name : kInstructionNames) {
                seen_instructions_.insert(canonical_key(dir / name));
            }
        }
    }

    std::optional<tool_batch> tool_runner::run_text(std::string_view answer) {
        std::string const revealed = aliases_->reveal(answer);
        auto              calls    = tool_call::extract(revealed);
        std::size_t const found    = calls.size();
        return execute_batch(std::move(calls), found);
    }

    std::optional<tool_batch> tool_runner::run_native(std::vector<ai::native_call> const& calls, bridge& transport) {
        std::vector<tool_call::call>    batch;
        std::unordered_set<std::string> answered;
        batch.reserve(calls.size());
        for (auto const& call : calls) {
            if (transport.is_answered(call.id)) {
                answered.insert(call.id);
                continue;
            }
            nlohmann::json    input = call.arguments;
            std::string const raw   = input.dump();
            if (auto const revealed = aliases_->reveal(raw); revealed != raw) {
                input = nlohmann::json::parse(revealed, nullptr, false);
                if (input.is_discarded() || !input.is_object()) {
                    input = call.arguments;
                }
            }
            tool_call::call converted;
            converted.name   = call.name;
            converted.input  = std::move(input);
            converted.id     = call.id;
            converted.source = tool_call::call_source::native;
            batch.push_back(std::move(converted));
        }

        auto const skip_note = std::string{"call already answered earlier; not re-executed"};
        if (batch.empty()) {
            std::vector<ai::tool_result_message> messages;
            messages.reserve(calls.size());
            for (auto const& call : calls) {
                messages.push_back({call.id, skip_note});
            }
            transport.append_tool_results(messages);
            transport.save();
            return tool_batch{};
        }

        auto batch_out = execute_batch(std::move(batch), calls.size());
        if (!batch_out) {
            return std::nullopt;
        }

        std::vector<ai::tool_result_message> messages;
        messages.reserve(calls.size());
        std::size_t slot = 0;
        for (auto const& call : calls) {
            if (answered.contains(call.id)) {
                messages.push_back({call.id, skip_note});
                continue;
            }
            std::string content;
            if (slot < batch_out->results.size()) {
                content = aliases_->hide(batch_out->results[slot].output);
            } else if (batch_out->results.empty()) {
                content = batch_out->blocks;
            } else {
                content = "call skipped (per-turn limit)";
            }
            messages.push_back({call.id, std::move(content)});
            ++slot;
        }
        if (!batch_out->extra.empty() && !messages.empty()) {
            messages.back().content += '\n';
            messages.back().content += batch_out->extra;
        }
        transport.append_tool_results(messages);
        transport.save();
        return batch_out;
    }

    std::optional<tool_batch> tool_runner::execute_batch(std::vector<tool_call::call> calls, std::size_t found) {
        last_cancelled_ = false;
        tool_batch_options exec_options;
        exec_options.yes       = config_->yes;
        exec_options.max_calls = config_->loop.max_calls_per_turn;
        exec_options.snapshot  = snapshot_;
        exec_options.authorize = [this](tool_call::call const& call, std::string& reason) {
            return permission_.allow(call, reason);
        };
        exec_options.on_start = [this](tool_call::call const& call) {
            if (display_->tool_start) {
                display_->tool_start(call);
            }
        };
        exec_options.on_result = [this](tool_call::call const& call, tool_result const& result) {
            // A chain-mode editor saw the call start over the bridge; close the
            // same entry here even if a later call aborts the batch.
            if (!config_->no_tools) {
                ask_bridge::tool_finished(call.id, call.name, result.content, to_exit_code(result.status), ok(result));
            }
        };
        exec_options.permission_policy = permission_.policy.get();
        exec_options.ask               = permission_.ask;
        exec_options.on_always         = permission_.on_always;
        exec_options.ask_question      = permission_.ask_question;
        exec_options.guard             = [this](tool_call::call const& call, std::string& reason) {
            if (call.name != "edit" || !call.input.contains("line") || call.input.contains("expect") ||
                call.input.contains("old") || call.input.contains("old-file"))
            {
                return true;
            }
            auto const paths = input_strings(call.input, "path");
            if (paths.empty()) {
                return true;
            }
            std::string const& path = paths.front();
            std::string const  key  = path_key(path);
            auto const         it   = read_versions_.find(key);
            if (it == read_versions_.end()) {
                reason =
                  "edit: read " + path + " before a line edit, or pass `expect`/`old` so a stale line fails loudly\n";
                return false;
            }
            if (it->second != file_stamp(key)) {
                reason = "edit: " + path + " changed since it was read; read it again, or pass `expect`/`old`\n";
                return false;
            }
            return true;
        };

        if (calls.empty()) {
            if (display_->usage) {
                display_->usage({});
            }
            return std::nullopt;
        }

        std::string       key;
        std::size_t const limit = config_->loop.max_calls_per_turn;
        std::size_t const count = limit != 0 && calls.size() > limit ? limit : calls.size();
        for (std::size_t index = 0; index < count; ++index) {
            auto const& call  = calls[index];
            key              += call.name;
            key              += '\0';
            key              += call.input.dump();
            key              += '\0';
            if (call.name == "read") {
                for (auto const& path : input_strings(call.input, "file")) {
                    key += path_key(path);
                    key += '=';
                    key += file_stamp(path_key(path));
                    key += '\0';
                }
            }
        }
        auto const key_hash = std::hash<std::string>{}(key);
        auto const inserted = seen_results_.insert(key_hash);
        if (!inserted.second) {
            ++repeated_results_;
            ++consecutive_repeats_;
            if (consecutive_repeats_ >= 8) {
                if (display_->status) {
                    display_->status("! stopping: the model repeated the same call too many times\n");
                }
                return std::nullopt;
            }
            if (!config_->no_tools && display_->status) {
                display_->status("  ! repeat call skipped\n");
            }
            std::string note  = "### Tool: repeat (skipped ";
            note             += std::to_string(repeated_results_);
            note             += ")\nThis exact call already ran; its result is above. Do not call it again. ";
            note             += "Make a different call or answer without a tool block.\n";
            return tool_batch{{}, aliases_->hide(note), {}};
        }
        consecutive_repeats_ = 0;

        tool_batch_result outcome;
        try {
            outcome = run_tool_calls(*chain_, std::move(calls), exec_options);
        } catch (prompt_error const& cancelled) {
            // A decline (or a hard policy deny) stops the batch. The loop ends
            // the turn instead of letting the exception escape; the partial
            // blocks still describe what ran before the refusal.
            last_cancelled_ = true;
            last_failed_    = true;
            seen_results_.erase(key_hash);
            return tool_batch{{}, std::string{cancelled.partial_output()}, {}, true};
        }
        if (outcome.calls.empty()) {
            seen_results_.erase(key_hash);
            return std::nullopt;
        }
        if (outcome.failed_calls.size() == outcome.calls.size()) {
            seen_results_.erase(key_hash);
        }

        for (auto const& result : outcome.results) {
            if ((result.name != "read" && result.name != "write") || !result.ok) {
                continue;
            }
            for (auto const& path : input_strings(result.input, "file")) {
                if (auto const stamp = file_stamp(path_key(path)); !stamp.empty()) {
                    read_versions_[path_key(path)] = stamp;
                }
            }
        }
        last_failed_ = std::ranges::any_of(outcome.failed_calls, [](std::string const& name) {
            return name == "edit" || name == "write" || name == "read";
        });

        // Inject a nearby AGENTS.md (and peers) after a read, so a file's own
        // directory instructions reach the model without a separate call. Each
        // file is injected at most once per turn.
        std::string discovered;
        for (auto const& result : outcome.results) {
            if (!result.ok || result.name != "read") {
                continue;
            }
            for (auto const& file : input_strings(result.input, "file")) {
                std::filesystem::path const path{file};
                auto const                  chain = upward_chain(path.parent_path(), env_of(*chain_).git_root);
                for (auto const& dir : chain) {
                    for (auto const name : kInstructionNames) {
                        auto const      candidate = dir / name;
                        std::error_code ec;
                        if (!std::filesystem::is_regular_file(candidate, ec) || ec) {
                            continue;
                        }
                        auto const canonical = canonical_key(candidate);
                        if (!seen_instructions_.insert(canonical).second) {
                            continue;
                        }
                        discovered += read_instruction(candidate);
                    }
                }
            }
        }

        std::string blocks = aliases_->hide(outcome.blocks);
        std::string extra;
        if (!discovered.empty()) {
            discovered  = aliases_->hide(discovered);
            blocks     += discovered;
            extra      += discovered;
        }
        if (!config_->no_tools) {
            if (found > outcome.calls.size() && display_->status) {
                display_->status(
                  "  ! dropped " + std::to_string(found - outcome.calls.size()) + " call(s); the per-turn limit is " +
                  std::to_string(config_->loop.max_calls_per_turn) + "\n");
            }
            if (display_->results) {
                display_->results(outcome, config_->tool_preview, config_->show_tools);
            }
        }

        bool const edited = std::ranges::any_of(outcome.calls, [](tool_call::call const& call) {
            return call.name == "edit" || call.name == "write" || call.name == "nolint";
        });

        if (edited && !config_->verify_command.empty()) {
            try {
                std::vector<std::string> verify_args{config_->verify_command};
                text::string_views const verify_views(verify_args);
                auto const  checked       = run_sub_prompt(*chain_, "cli", verify_views, std::nullopt, nullptr, false);
                std::string verify_block  = "### Tool: verify\n";
                verify_block             += aliases_->hide(checked.out);
                if (!verify_block.ends_with('\n')) {
                    verify_block += '\n';
                }
                blocks += verify_block;
                extra  += verify_block;
                if (!config_->no_tools && display_->status) {
                    display_->status("  ⚙ verify " + config_->verify_command + "\n");
                }
            } catch (std::exception const& failure) {
                if (display_->status) {
                    display_->status("  ! verify failed: " + std::string(failure.what()) + "\n");
                }
            }
        }

        if (edited && tidy_active_) {
            auto const files = edited_source_files(outcome);
            if (!files.empty()) {
                auto const change = clang_tidy_recheck(*chain_, files, tidy_baseline_);
                if (!change.empty()) {
                    std::string const hidden  = aliases_->hide(change);
                    blocks                   += hidden;
                    extra                    += hidden;
                    if (!config_->no_tools && display_->status) {
                        display_->status("  ⚙ clang-tidy recheck (" + std::to_string(files.size()) + " file(s))\n");
                    }
                }
            }
        }

        tool_batch batch;
        batch.results = outcome.results;
        batch.blocks  = std::move(blocks);
        batch.extra   = std::move(extra);
        return batch;
    }

} // namespace dana::agents
