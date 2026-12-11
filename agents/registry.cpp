#include "agent.hpp"

#include <array>
#include <cstdlib>
#include <print>
#include <string_view>

namespace dana::agents {

    namespace {

        struct entry {
            agent_info    info{};
            agent_factory factory = nullptr;
        };

        constexpr std::size_t kCapacity = 64;

        std::array<entry, kCapacity> registry{};
        std::size_t                  count = 0;

        [[noreturn]] void fail(char const* message, std::string_view name) {
            std::println(stderr, "prompt: agent registry: {} '{}'", message, name);
            std::abort();
        }

    } // namespace

    bool register_agent(agent_info info, agent_factory factory) noexcept {
        if (info.name.empty()) {
            fail("empty name for", info.name);
        }
        if (factory == nullptr) {
            fail("null factory for", info.name);
        }
        for (std::size_t index = 0; index < count; ++index) {
            if (registry.at(index).info.name == info.name) {
                fail("duplicate name", info.name);
            }
            if (registry.at(index).info.color == info.color) {
                fail("duplicate color for", info.name);
            }
        }
        if (count >= kCapacity) {
            fail("registry capacity exceeded at", info.name);
        }
        registry.at(count) = entry{.info = info, .factory = factory};
        ++count;
        return true;
    }

    std::unique_ptr<agent> create_agent(std::string_view name) {
        for (std::size_t index = 0; index < count; ++index) {
            if (registry.at(index).info.name == name) {
                return registry.at(index).factory();
            }
        }
        return nullptr;
    }

    std::vector<agent_info> list_agents() {
        std::vector<agent_info> out;
        out.reserve(count);
        for (std::size_t index = 0; index < count; ++index) {
            out.push_back(registry.at(index).info);
        }
        return out;
    }

    agent_info const* find_agent_info(std::string_view name) {
        for (std::size_t index = 0; index < count; ++index) {
            if (registry.at(index).info.name == name) {
                return &registry.at(index).info;
            }
        }
        return nullptr;
    }

} // namespace dana::agents
