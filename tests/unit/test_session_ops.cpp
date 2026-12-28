// Turn boundaries and the revert/fork primitives in acp/session: capture,
// truncation of every transcript array, state restoration, fork provenance and
// best-effort synthesis for legacy records.
#include "../../acp/session.hpp"
#include "../../core/state.hpp"

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <nlohmann/json.hpp>
#include <print>
#include <string>
#include <unistd.h>

using namespace dana;

namespace {

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    std::filesystem::path scratch() {
        static std::atomic<int> counter{0};
        auto const              dir =
          std::filesystem::temp_directory_path() /
          std::format("dana-session-ops-{}-{}", static_cast<std::int64_t>(::getpid()), counter.fetch_add(1));
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        return dir;
    }

    void add_turn(acp::session_record& record, std::string const& text, std::int64_t tokens) {
        acp::append_turn_boundary(record, text);
        record.history.push_back(nlohmann::json{
          {"role", "user"},
          {"text",   text}
        });
        record.history.push_back(nlohmann::json{
          {"role",      "assistant"},
          {"text", "answer " + text}
        });
        record.messages.push_back(nlohmann::json{
          {   "role", "user"},
          {"content",   text}
        });
        record.messages.push_back(nlohmann::json{
          {   "role",      "assistant"},
          {"content", "answer " + text}
        });
        record.timeline.push_back(nlohmann::json{
          {"kind", "user"},
          {"text",   text}
        });
        record.timeline.push_back(nlohmann::json{
          {"kind",      "assistant"},
          {"text", "answer " + text}
        });
        record.tokens_input        += tokens;
        record.tokens_output       += tokens;
        record.tokens_total        += tokens * 2;
        record.context_tokens       = tokens;
        record.chain_facts["last"]  = text;
    }

    void test_boundaries_and_revert() {
        auto const dir = scratch();
        ::setenv("PROMPT_STATE_DIR", dir.string().c_str(), 1);
        std::string error;

        acp::session_record record;
        record.id      = "sess_ops";
        record.kind    = "tui";
        record.cwd     = dir;
        record.title   = "Ops";
        record.created = 100;
        record.updated = 100;

        add_turn(record, "one", 10);
        add_turn(record, "two", 20);
        add_turn(record, "three", 30);
        check(acp::turn_boundary_count(record) == 3, "three turn boundaries are recorded");
        check(acp::save(record, error), "the session saves");

        auto loaded = acp::load("sess_ops", error);
        check(loaded.has_value(), "the session loads");
        if (!loaded) {
            return;
        }
        check(acp::turn_boundary_count(*loaded) == 3, "turn boundaries survive a round trip");
        check(loaded->history.size() == 6 && loaded->messages.size() == 6 && loaded->timeline.size() == 6,
              "all transcript arrays round-trip");

        // Fork before turn 3 keeps turns 1-2 and records provenance.
        auto forked = acp::fork_session("sess_ops", 2, error);
        check(forked.has_value(), "forking at boundary 2 succeeds");
        std::string fork_id;
        if (forked) {
            fork_id = forked->id;
            check(forked->id != "sess_ops", "the fork has a new id");
            check(forked->history.size() == 4, "the fork keeps the first two turns of history");
            check(forked->messages.size() == 4 && forked->timeline.size() == 4,
                  "the fork keeps the first two turns of messages and timeline");
            check(acp::turn_boundary_count(*forked) == 2, "the fork has two turn boundaries");
            check(forked->fork_session_id == "sess_ops", "the fork records its source session");
            check(forked->fork_boundary == record.turns.at(2).value("id", std::string{}),
                  "the fork records the boundary id");
            check(forked->title == "Ops (fork)", "the fork title is derived from the source");
            check(forked->chain_facts.value("last", std::string{}) == "two",
                  "the fork restores chain facts from the boundary snapshot");
            check(forked->tokens_input == 30 && forked->tokens_output == 30,
                  "the fork restores usage from the boundary snapshot");

            auto stored_fork = acp::load(forked->id, error);
            check(stored_fork.has_value(), "the fork is stored");
            if (stored_fork) {
                check(stored_fork->fork_session_id == "sess_ops", "fork provenance is persisted");
            }
        }

        // The source is untouched by the fork.
        auto source = acp::load("sess_ops", error);
        check(source && source->history.size() == 6, "forking leaves the source intact");

        // Revert the source before turn 2: keep only turn 1.
        check(acp::revert_session("sess_ops", 1, error), "reverting to boundary 1 succeeds");
        auto reverted = acp::load("sess_ops", error);
        check(reverted.has_value(), "the reverted session loads");
        if (reverted) {
            check(reverted->history.size() == 2, "revert trims history");
            check(reverted->messages.size() == 2, "revert trims messages");
            check(reverted->timeline.size() == 2, "revert trims timeline");
            check(acp::turn_boundary_count(*reverted) == 1, "revert trims the turn boundaries");
            check(reverted->tokens_input == 10 && reverted->tokens_total == 20,
                  "revert restores token usage from the boundary snapshot");
            check(reverted->chain_facts.value("last", std::string{}) == "one",
                  "revert restores chain facts from the boundary snapshot");
        }

        // Boundary validation.
        check(!acp::fork_session("sess_ops", 0, error).has_value(), "forking at boundary 0 is rejected");
        check(!acp::fork_session("sess_ops", 9, error).has_value(), "forking past the head is rejected");

        // Reverting before turn 1 clears the conversation and removes the row.
        check(acp::revert_session("sess_ops", 0, error), "reverting to boundary 0 succeeds");
        check(!acp::load("sess_ops", error).has_value(), "reverting to boundary 0 removes the stored session");
        check(!acp::revert_session("sess_ops", 0, error), "reverting a missing session fails");

        // The fork survives its source being removed: provenance falls back to
        // metadata and re-saving it does not trip the lineage foreign key.
        auto surviving = acp::load(fork_id, error);
        check(surviving.has_value() && surviving->fork_session_id == "sess_ops",
              "the fork keeps its provenance after the source is removed");
        if (surviving) {
            check(acp::save(*surviving, error), "re-saving a fork whose source is gone succeeds");
        }

        state::close();
        ::unsetenv("PROMPT_STATE_DIR");
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    void test_legacy_synthesis() {
        auto const dir = scratch();
        ::setenv("PROMPT_STATE_DIR", dir.string().c_str(), 1);
        std::string error;

        // A record saved before turn boundaries existed: no `turns` metadata.
        acp::session_record record;
        record.id      = "sess_legacy";
        record.kind    = "tui";
        record.cwd     = dir;
        record.title   = "Legacy";
        record.created = 100;
        record.updated = 100;
        for (auto const& text : {"first", "second"}) {
            record.history.push_back(nlohmann::json{
              {"role", "user"},
              {"text",   text}
            });
            record.history.push_back(nlohmann::json{
              {"role",                   "assistant"},
              {"text", "answer " + std::string(text)}
            });
            record.timeline.push_back(nlohmann::json{
              {"kind", "user"},
              {"text",   text}
            });
            record.timeline.push_back(nlohmann::json{
              {"kind",                   "assistant"},
              {"text", "answer " + std::string(text)}
            });
        }
        check(acp::save(record, error), "the legacy session saves");

        auto loaded = acp::load("sess_legacy", error);
        check(loaded.has_value(), "the legacy session loads");
        if (!loaded) {
            return;
        }
        check(acp::turn_boundary_count(*loaded) == 2, "legacy turns are synthesized from the timeline");
        check(loaded->turns.at(1).value("text", std::string{}) == "second",
              "the synthesized boundary keeps the user text");

        check(acp::revert_session("sess_legacy", 1, error), "reverting a legacy session succeeds");
        auto reverted = acp::load("sess_legacy", error);
        check(reverted && reverted->history.size() == 2 && reverted->timeline.size() == 2,
              "reverting a legacy session trims its transcript");

        state::close();
        ::unsetenv("PROMPT_STATE_DIR");
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

} // namespace

int main() {
    test_boundaries_and_revert();
    test_legacy_synthesis();
    return failures == 0 ? 0 : 1;
}
