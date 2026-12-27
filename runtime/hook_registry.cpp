#include "hook_registry.hpp"

#include "basic_context.hpp"

#include <algorithm>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

namespace dana {

    namespace {

        struct registry {
            std::vector<tool_hook>             tool_hooks;
            std::vector<input_filter_factory>  input_filters;
            std::vector<output_filter_factory> output_filters;
            std::vector<exit_hook_fn>          exit_hooks;
        };

        registry& hooks() {
            static registry instance;
            return instance;
        }

        // Built-in presentation hook: `--head N` caps out_event output only.
        // It is registered at startup like any other output filter and keeps its
        // per-invocation line budget in the filter closure.
        [[maybe_unused]] bool const registered_head_filter = [] {
            register_output_filter([] {
                struct head_state {
                    std::optional<std::size_t> remaining;
                    bool                       stopped = false;
                };
                auto const state = std::make_shared<head_state>();
                if (auto const head = context.head_lines()) {
                    state->remaining = head;
                    state->stopped   = *head == 0;
                }
                return [state](output_stream const stream, std::string& chunk) {
                    if (stream != output_stream::out || !state->remaining) {
                        return;
                    }
                    if (state->stopped) {
                        chunk.clear();
                        return;
                    }
                    std::size_t pos = 0;
                    while (pos < chunk.size() && *state->remaining > 0) {
                        auto const newline = chunk.find('\n', pos);
                        if (newline == std::string::npos) {
                            pos = chunk.size();
                            break;
                        }
                        pos = newline + 1;
                        --*state->remaining;
                    }
                    if (*state->remaining == 0) {
                        state->stopped = true;
                    }
                    chunk.resize(pos);
                };
            });
            return true;
        }();

    } // namespace

    void register_tool_hook(tool_hook const hook) {
        if (hook.pre != nullptr || hook.post != nullptr) {
            hooks().tool_hooks.push_back(hook);
        }
    }

    void register_input_filter(input_filter_factory factory) {
        if (factory) {
            hooks().input_filters.push_back(std::move(factory));
        }
    }

    void register_output_filter(output_filter_factory factory) {
        if (factory) {
            hooks().output_filters.push_back(std::move(factory));
        }
    }

    void register_exit_hook(exit_hook_fn hook) {
        if (hook) {
            hooks().exit_hooks.push_back(std::move(hook));
        }
    }

    invocation_hooks::invocation_hooks() {
        auto const& all = hooks();
        m_input.reserve(all.input_filters.size());
        for (auto const& factory : all.input_filters) {
            if (auto filter = factory()) {
                m_input.push_back(std::move(filter));
            }
        }
        m_output.reserve(all.output_filters.size());
        for (auto const& factory : all.output_filters) {
            if (auto filter = factory()) {
                m_output.push_back(std::move(filter));
            }
        }
    }

    void invocation_hooks::apply_input(std::string& text) {
        for (auto const& filter : m_input) {
            filter(text);
        }
    }

    void invocation_hooks::apply_output(output_stream const stream, std::string& chunk) {
        for (auto const& filter : m_output) {
            filter(stream, chunk);
        }
    }

    void run_tool_pre() {
        for (auto const& hook : hooks().tool_hooks) {
            if (hook.pre != nullptr) {
                hook.pre();
            }
        }
    }

    void run_tool_post() {
        for (auto const& hook : hooks().tool_hooks | std::views::reverse) {
            if (hook.post != nullptr) {
                hook.post();
            }
        }
    }

    void run_exit_hooks(exit_info const& info) {
        for (auto const& hook : hooks().exit_hooks) {
            hook(info);
        }
    }

} // namespace dana
