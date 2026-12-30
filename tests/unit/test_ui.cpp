// UI component layer: codecs, action binding, wire lowering, text rendering,
// and the reflection/fallback member iteration seam.
#include "../../ui/component.hpp"

#include <cstdio>
#include <nlohmann/json.hpp>
#include <print>
#include <string>
#include <vector>

using namespace dana::ui;

namespace {

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    struct payload {
        std::string name;
        int         count = 0;
    };

    struct picker {
        std::string                           title;
        std::vector<std::string>              choices;
        std::copyable_function<void(payload)> on_pick;
        std::copyable_function<void()>        on_close;
    };

    struct card {
        std::string                    title;
        std::vector<node>              children;
        std::copyable_function<void()> on_close;
    };

    std::string render_text(card const& value) {
        std::string out = value.title;
        for (auto const& child : value.children) {
            auto const text = child.text();
            if (!text.empty()) {
                if (!out.empty() && out.back() != '\n') {
                    out += '\n';
                }
                out += text;
            }
        }
        return out;
    }

    struct fake_sink final : sink {
        std::vector<wire_component>                             emitted;
        std::vector<std::function<void(nlohmann::json const&)>> handlers;

        std::string bind_action(std::function<void(nlohmann::json const&)> handler) override {
            handlers.push_back(std::move(handler));
            return "act_" + std::to_string(handlers.size());
        }

        void emit_component(wire_component const& component) override {
            emitted.push_back(component);
        }
    };

} // namespace

#if !DANA_UI_HAS_REFLECTION
namespace dana::ui {

    template <>
    struct fields<::payload> {
        [[maybe_unused]] static constexpr std::string_view kind = "payload";

        static auto get() {
            return std::tuple{
              field{ "name",  &::payload::name},
              field{"count", &::payload::count},
            };
        }
    };

    template <>
    struct fields<::picker> {
        [[maybe_unused]] static constexpr std::string_view kind = "picker";

        static auto get() {
            return std::tuple{
              field{   "title",    &::picker::title},
              field{ "choices",  &::picker::choices},
              field{ "on_pick",  &::picker::on_pick},
              field{"on_close", &::picker::on_close},
            };
        }
    };

    template <>
    struct fields<::card> {
        [[maybe_unused]] static constexpr std::string_view kind = "card";

        static auto get() {
            return std::tuple{
              field{   "title",    &::card::title},
              field{"children", &::card::children},
              field{"on_close", &::card::on_close},
            };
        }
    };

} // namespace dana::ui
#endif

namespace {

    void test_codecs() {
        check(encode(true).get<bool>(), "bool encodes");
        check(encode(42).get<int>() == 42, "int encodes");
        check(encode(std::string{"hi"}).get<std::string>() == "hi", "string encodes");
        check(encode(severity::warning).get<std::string>() == "warning", "severity encodes by name");
        check(decode<severity>(nlohmann::json(std::string{"error"})) == severity::error, "severity decodes by name");
        check(decode<severity>(nlohmann::json(std::string{"nope"})) == severity::info,
              "unknown severity falls back to info");
        check(encode(align::right).get<std::string>() == "right", "align encodes by name");
        check(decode<align>(nlohmann::json(std::string{"center"})) == align::center, "align decodes by name");

        auto const list = encode(std::vector<int>{1, 2, 3});
        check(list.is_array() && list.size() == 3, "vector encodes as an array");
        check(decode<std::vector<int>>(list).at(1) == 2, "vector decodes");

        auto const maybe = encode(std::optional<std::string>{"x"});
        check(maybe.get<std::string>() == "x", "optional encodes its value");
        check(!decode<std::optional<std::string>>(nlohmann::json(nullptr)).has_value(), "null optional decodes");

        check(encode(direction::horizontal).get<std::string>() == "horizontal", "direction encodes by name");
        check(decode<direction>(nlohmann::json(std::string{"horizontal"})) == direction::horizontal,
              "direction decodes by name");

        auto const encoded_payload = encode(payload{.name = "n", .count = 3});
        check(encoded_payload.value("name", "") == "n", "aggregate encodes a string member");
        check(encoded_payload.value("count", 0) == 3, "aggregate encodes an int member");
        auto const decoded_payload = decode<payload>(encoded_payload);
        check(decoded_payload.name == "n" && decoded_payload.count == 3, "aggregate decodes");
    }

    void test_wire_and_actions() {
        fake_sink   target;
        bool        picked = false;
        bool        closed = false;
        std::string got_name;
        int         got_count = 0;

        picker value{
          .title   = "Pick one",
          .choices = {"a", "b"},
          .on_pick =
            [&](payload p) {
                picked    = true;
                got_name  = std::move(p.name);
                got_count = p.count;
                      },
          .on_close =
            [&] {
                closed = true;
                      },
        };

        emit(target, value);
        check(target.emitted.size() == 1, "one component is emitted");
        auto const& wire = target.emitted.front();
        check(wire.kind == "picker", "the wire kind comes from the type name");
        check(wire.data.value("title", "") == "Pick one", "data fields are serialized");
        check(wire.data.at("choices").size() == 2, "vector fields are serialized");
        check(!wire.data.contains("on_pick"), "callbacks are not serialized as data");
        check(wire.actions.value("on_pick", "") == "act_1", "on_pick is lowered to a token");
        check(wire.actions.value("on_close", "") == "act_2", "on_close is lowered to a token");

        target.handlers.at(0)(nlohmann::json{
          { "name", "b"},
          {"count",   7}
        });
        check(picked && got_name == "b" && got_count == 7, "the pick action decodes its payload");
        target.handlers.at(1)(nlohmann::json::object());
        check(closed, "the close action runs without a payload");

        // A callback-less action field must not produce a token.
        fake_sink    empty_target;
        notification note{.title = "Hi", .body = "There", .on_click = {}, .on_close = {}};
        emit(empty_target, note);
        check(empty_target.emitted.size() == 1, "a notification is emitted");
        check(empty_target.emitted.front().actions.empty(), "unset callbacks do not bind tokens");
    }

    void test_render_text() {
        table grid;
        grid.columns = {{.header = "Name"}, {.header = "Value"}};
        grid.rows    = {
          { table::cell{"a"},  table::cell{"1"}},
          {table::cell{"bb"}, table::cell{"22"}},
        };
        auto const text = render_text(grid);
        check(text.find("Name") != std::string::npos && text.find("Value") != std::string::npos,
              "table renders headers");
        check(text.find("bb") != std::string::npos && text.find("22") != std::string::npos, "table renders cells");

        alert const warn{.level = severity::warning, .title = "Careful", .body = "Check this"};
        check(render_text(warn) == "Careful\nCheck this", "alert renders title and body");

        question ask;
        ask.items.push_back(question::item{
          .header   = "Pick",
          .question = "Which?",
          .options  = {{.label = "A", .description = "first"}, {.label = "B", .description = {}}},
        });
        auto const rendered = render_text(ask);
        check(rendered.find("Pick") != std::string::npos && rendered.find("Which?") != std::string::npos,
              "question renders header and prompt");
        check(rendered.find("A: first") != std::string::npos, "question renders option descriptions");
    }

    void test_nested_components() {
        fake_sink target;
        bool      closed = false;
        card      panel{
          .title    = "Panel",
          .children = {node(markdown{.text = "**hi**"})},
          .on_close =
            [&] {
                closed = true;
            },
        };
        box root{
          .dir      = direction::vertical,
          .children = {node(std::move(panel)), node(thinking{.id = "t1", .text = "why", .expanded = false})},
          .title    = "Root",
        };

        auto const wire = to_wire(root, target);
        check(wire.kind == "box", "a container lowers to its own kind");
        check(wire.data.value("dir", "") == "vertical", "container direction is serialized");
        check(wire.data.value("title", "") == "Root", "container title is serialized");
        auto const& children = wire.data.at("children");
        check(children.is_array() && children.size() == 2, "child nodes lower to a nested array");
        check(children.at(0).value("kind", "") == "card", "a nested node keeps its kind");
        check(children.at(0).at("component").value("title", "") == "Panel", "a nested node keeps its data");
        auto const& nested_children = children.at(0).at("component").at("children");
        check(nested_children.is_array() && nested_children.size() == 1, "nested nodes recurse");
        check(nested_children.at(0).value("kind", "") == "markdown", "a nested leaf keeps its kind");
        check(nested_children.at(0).at("component").value("text", "") == "**hi**", "a nested leaf keeps its data");
        check(children.at(0).at("actions").value("on_close", "") == "act_1", "a nested action is lowered to a token");
        check(children.at(1).value("kind", "") == "thinking", "a second child keeps its kind");
        check(!children.at(1).contains("actions"), "a child without callbacks omits actions");

        target.handlers.at(0)(nlohmann::json::object());
        check(closed, "a nested action token dispatches its callback");

        check(render_text(root).find("Panel") != std::string::npos, "box renders child text");
        check(render_text(root).find("why") != std::string::npos, "box renders nested leaf text");
        check(node(thinking{.id = "t", .text = "x"}).ui_only(), "node reports UI-only children");
        check(!node(markdown{.text = "x"}).ui_only(), "node reports data children");
    }

    void test_new_components() {
        fake_sink target;
        emit(target, thinking{.id = "t1", .text = "plan", .expanded = true});
        check(target.emitted.back().kind == "thinking", "thinking lowers to its kind");
        check(target.emitted.back().ui_only, "thinking is UI-only");
        check(target.emitted.back().data.value("expanded", false), "thinking carries its fold state");

        emit(target, cli{.id = "c1", .text = "out", .plain = true, .folded = true});
        check(target.emitted.back().kind == "cli", "cli lowers to its kind");
        check(target.emitted.back().data.value("plain", false), "cli carries its plain flag");
        check(target.emitted.back().data.value("folded", false), "cli carries its fold flag");

        emit(target, input{.text = "draft", .placeholder = "type", .focused = false, .multiline = false});
        check(target.emitted.back().kind == "input", "input lowers to its kind");
        check(target.emitted.back().ui_only, "input is UI-only");
        check(target.emitted.back().data.value("placeholder", "") == "type", "input carries its placeholder");

        emit(target,
             output_box{
               .id          = "o1",
               .children    = {node(markdown{.text = "body"})},
               .title       = "Output",
               .agent       = "build",
               .model       = "stub",
               .duration_ms = 12,
               .exit_code   = 0,
               .folded      = true,
             });
        check(target.emitted.back().kind == "output_box", "output_box lowers to its kind");
        check(target.emitted.back().data.value("title", "") == "Output", "output_box carries its title");
        check(target.emitted.back().data.at("children").at(0).value("kind", "") == "markdown",
              "output_box nests its children");
    }

    void test_emitted_component() {
        fake_sink  target;
        markdown   doc{.text = "hello"};
        auto const emitted = make_emitted(doc);
        check(emitted.text && emitted.text() == "hello", "emitted component renders text");
        check(!emitted.ui_only, "markdown is not UI-only");
        emitted.dispatch(target);
        check(target.emitted.size() == 1 && target.emitted.front().kind == "markdown",
              "emitted component dispatches to a sink");

        notification note{.title = "T", .body = "B", .on_click = {}, .on_close = {}};
        auto const   ui_only = make_emitted(note);
        check(ui_only.ui_only, "notifications are UI-only");
    }

} // namespace

int main() {
    test_codecs();
    test_wire_and_actions();
    test_render_text();
    test_nested_components();
    test_new_components();
    test_emitted_component();

    if (failures != 0) {
        std::println(stderr, "{} ui check(s) failed", failures);
        return 1;
    }
    std::println("all ui tests passed");
    return 0;
}
