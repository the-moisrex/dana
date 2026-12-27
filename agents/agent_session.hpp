#pragma once

// The opened provider session and the per-turn mechanics an agent node drives.
// This is not an agent controller: the node owns its toolset, instructions,
// permission and turn loop; the session owns the provider transport, fallback
// model, chat handoff and persistence.

#include "../ai/cli.hpp"
#include "../ai/sink_session.hpp"
#include "../runtime/alias.hpp"
#include "../runtime/catalog_snapshot.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_exec.hpp"
#include "agent_flags.hpp"
#include "agent_ui.hpp"
#include "bridge.hpp"
#include "context_policy.hpp"
#include "permission.hpp"
#include "toolset.hpp"
#include "turn_driver.hpp"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dana {
    struct basic_context;
} // namespace dana

namespace dana::agents {

    struct [[nodiscard]] transport_spec {
        std::vector<nlohmann::json> tools;
        std::string                 system_prompt;
        std::string                 catalog_fingerprint;
    };

    struct [[nodiscard]] agent_session {
        explicit agent_session(agent_flags flags);

        agent_session(agent_session const&)            = delete;
        agent_session& operator=(agent_session const&) = delete;
        agent_session(agent_session&&)                 = delete;
        agent_session& operator=(agent_session&&)      = delete;
        ~agent_session()                               = default;

        // Resolve the provider, parse its options and prepare the display. Returns
        // false when `--list` or `--print-session` answered without a session.
        bool prepare();

        // Apply the node's base toolset, capability grant and instructions.
        void configure(toolset base_tools, access granted_mask, std::string instructions);

        // Answer `--print-prompt` without opening a provider session. Returns true
        // when it handled the invocation.
        bool print_prompt(bool single_turn);

        // Open the provider transport and build the first prompt/loop options.
        void start();

        // Run the one-turn, no-tools plain path and publish its result.
        void run_single_turn();

        // One provider turn, including chat handoff and fallback-model retry.
        ai::turn_result                  turn(std::string_view prompt);
        void                             after_turn();
        void                             save();
        void                             set_final_step(bool final);
        [[nodiscard]] static std::string pending_background();

        [[nodiscard]] loop_options        make_loop_options() const;
        [[nodiscard]] resolved_permission resolve(permission_gate gate);

        [[nodiscard]] std::string const& initial_prompt() const noexcept {
            return initial_;
        }

        [[nodiscard]] basic_context& agent_view() noexcept {
            return agent_view_;
        }

        [[nodiscard]] basic_context const& agent_view() const noexcept {
            return agent_view_;
        }

        [[nodiscard]] alias::table const& aliases() const noexcept {
            return aliases_;
        }

        [[nodiscard]] agent_flags const& flags() const noexcept {
            return flags_;
        }

        [[nodiscard]] toolset const& tools() const noexcept {
            return tools_;
        }

        [[nodiscard]] bool native() const noexcept {
            return native_;
        }

        [[nodiscard]] bool chat_mode() const noexcept {
            return chat_mode_;
        }

        [[nodiscard]] std::string const& provider() const noexcept {
            return provider_;
        }

        [[nodiscard]] ai::provider_info const& provider_info() const noexcept {
            return *provider_info_;
        }

        [[nodiscard]] agent_ui& ui() noexcept {
            return ui_;
        }

        [[nodiscard]] catalog_snapshot const* snapshot() const noexcept {
            return &snapshot_;
        }

        [[nodiscard]] bridge& operations() const noexcept {
            return transport_->operations();
        }

        void append_session_text(std::string_view text);

        [[nodiscard]] std::string const& session_context() const noexcept {
            return session_context_;
        }

      private:
        [[nodiscard]] std::unique_ptr<opened_transport>
                           open_transport(std::string_view model_override, transport_spec const& spec, bool fresh_chat);
        [[nodiscard]] bool open_fresh_chat(std::string_view next_step);

        basic_context* ctx_;
        agent_flags    flags_;
        basic_context  agent_view_;
        alias::table   aliases_;

        std::string              provider_;
        ai::provider_info const* provider_info_ = nullptr;
        ai::sink_setup           setup_;
        std::string              model_;

        bool             json_     = false;
        bool             no_color_ = false;
        bool             raw_      = false;
        agent_ui         ui_;
        transport_policy transport_policy_;

        bool                        native_    = false;
        bool                        chat_mode_ = false;
        toolset                     tools_;
        std::string                 catalog_;
        std::string                 fingerprint_;
        std::string                 instructions_;
        std::vector<nlohmann::json> native_defs_;
        std::string                 system_;
        std::string                 full_initial_;
        std::string                 initial_;
        transport_spec              tspec_;
        catalog_snapshot            snapshot_;

        std::unique_ptr<opened_transport> transport_;
        loop_options                      loop_;
        chat_context_policy               chat_policy_;
        std::string                       chat_setup_;
        std::string                       original_task_;
        std::string                       last_answer_;
        std::string                       recent_tool_blocks_;
        std::string                       pending_handoff_prompt_;
        std::string                       active_model_;
        std::string                       fallback_;
        std::string                       session_context_;

        int  turn_number_       = 0;
        bool switched_model_    = false;
        bool send_initial_next_ = false;
        bool saw_no_action_     = false;
    };

} // namespace dana::agents
