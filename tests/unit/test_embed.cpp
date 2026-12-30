#include "../../runtime/args.hpp"
#include "../../runtime/errors.hpp"

#include <array>
#include <cstdio>
#include <initializer_list>
#include <print>
#include <string>
#include <string_view>
#include <utility>

using namespace dana;

namespace {

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    void check_eq(std::string_view got, std::string_view want, char const* what) {
        if (got != want) {
            std::println(
              stderr,
              "FAIL: {}\n  got:  [{:.{}}]\n  want: [{:.{}}]",
              what,
              got.data(),
              static_cast<int>(got.size()),
              want.data(),
              static_cast<int>(want.size()));
            ++failures;
        }
    }

    // `basic_context` holds references, so the fixture owns the storage it points at.
    struct fixture {
        std::vector<std::string_view> args;
        facts                         prior;
        environment                   env;
        stdin_source                  in;

        fixture(std::initializer_list<std::string_view> arguments) : args(arguments) {}

        [[nodiscard]] basic_context make() {
            return {"test", args, prior, env, in};
        }

        template <typename Fn>
        decltype(auto) with_context(Fn&& fn) {
            auto                      c = make();
            dana::dynamic_scope const scope{c};
            return std::forward<Fn>(fn)();
        }
    };

    fixture make_ctx(std::initializer_list<std::string_view> args) {
        return fixture{args};
    }

    // --num numbers the kept lines relative to the (possibly --head-trimmed)
    // content, right-aligns to the width of the last number, and keeps the input's
    // trailing-newline-ness so the surrounding fence stays byte-stable.
    void test_number_lines() {
        check_eq(number_lines("a\nb\n", true), "1 | a\n2 | b\n", "numbers each line");
        check_eq(number_lines("a\nb\n", false), "a\nb\n", "leaves the text alone when off");
        check_eq(number_lines("", true), "", "empty text stays empty");

        // Two-digit content right-aligns the single-digit numbers too.
        std::string twelve;
        for (int i = 1; i <= 12; ++i) {
            twelve += "line ";
            twelve += std::to_string(i);
            twelve += '\n';
        }
        check(number_lines(twelve, true).starts_with(" 1 | line 1\n"),
              "single digits are padded to the width of the last");
        check(number_lines(twelve, true).contains("12 | line 12\n"), "the last line keeps its number");

        // No final newline in, no final newline out.
        check_eq(number_lines("x", true), "1 | x", "a missing trailing newline is preserved");
        check_eq(number_lines("\n", true), "1 | \n", "blank input is one numbered line");
    }

    void test_file_options_or_throw() {
        {
            auto       ctx  = make_ctx({"--num"});
            auto const opts = ctx.with_context([&] {
                return file_options_or_throw();
            });
            check(opts.numbered, "--num sets numbered");
            check(!opts.head_lines.has_value(), "--num alone leaves --head unset");
        }
        {
            auto       ctx  = make_ctx({"--numbered", "--input-head", "5"});
            auto const opts = ctx.with_context([&] {
                return file_options_or_throw();
            });
            check(opts.numbered, "--numbered sets numbered");
            check(opts.head_lines == 5, "--input-head keeps its value");
        }
        {
            auto       ctx  = make_ctx({"file.cpp", "--num"});
            auto const opts = ctx.with_context([&] {
                return file_options_or_throw();
            });
            check(opts.numbered, "the flag is found among the FILE arguments");
        }

        auto const expect_message =
          [](std::initializer_list<std::string_view> args, std::string_view want, char const* what) {
              try {
                  auto fixture = make_ctx(args);
                  std::ignore  = fixture.with_context([&] {
                      return file_options_or_throw();
                  });
                  std::println(stderr, "FAIL: {} (no exception)", what);
                  ++failures;
              } catch (tool_error const& e) {
                  check(e.exit_code() == 2, what);
                  check_eq(e.what(), want, what);
              }
          };
        expect_message({"--input-head", "abc"},
                       "--input-head requires a non-negative integer\n",
                       "a bad --input-head is a usage error");
        expect_message({"--input-head"},
                       "Missing value for --input-head\n",
                       "a dangling --input-head is a usage error");
    }

    void test_is_number_flag() {
        check(is_number_flag("--num"), "--num is a number flag");
        check(is_number_flag("--numbered"), "--numbered is a number flag");
        check(!is_number_flag("--head"), "--head is not a number flag");
        check(!is_number_flag("--num=1"), "only the exact spellings count");
    }

    // The FILE-argument helpers drop --head's value and the number flags, so a
    // prompt never treats them as paths.
    void test_argument_filtering() {
        auto ctx  = make_ctx({"--num", "a.cpp", "--input-head", "3", "--numbered", "b.cpp"});
        auto args = ctx.with_context([&] {
            return positional_args();
        });
        check(args.size() == 2 && args[0] == "a.cpp" && args[1] == "b.cpp", "positional_args drops the flags");

        auto files = ctx.with_context([&] {
            return collect_file_args();
        });
        check(files.files.empty(), "non-existent paths are not files");
        check(files.missing.size() == 2 && files.missing[0] == "a.cpp" && files.missing[1] == "b.cpp",
              "collect_file_args reports the missing ones without the flags");
    }

    // The shared help helpers keep every file prompt's usage and Options block
    // identical.
    void test_help_helpers() {
        check_eq(file_usage_help("fix"),
                 "Usage: prompt fix [--input-head N] [--num] [FILE...]\n"
                 "       some-command | prompt fix [--input-head N] [--num] [FILE...]\n",
                 "default usage lines");
        check_eq(file_usage_help("ci", "", "echo \"task description\""),
                 "Usage: prompt ci [--input-head N] [--num]\n"
                 "       echo \"task description\" | prompt ci [--input-head N] [--num]\n",
                 "custom pipe and empty tail");
        check_eq(file_usage_help("skill", "[FILE...]", "some-command", "<name>"),
                 "Usage: prompt skill <name> [--input-head N] [--num] [FILE...]\n"
                 "       some-command | prompt skill <name> [--input-head N] [--num] [FILE...]\n",
                 "prefix goes before the flags");
        check_eq(file_usage_help("cmake", "[--exclude PATTERN]", ""),
                 "Usage: prompt cmake [--input-head N] [--num] [--exclude PATTERN]\n",
                 "an empty pipe drops the second line");

        check_eq(file_options_help("the embedded context"),
                 "  --input-head N   Keep only the first N lines of the embedded context\n"
                 "  --num      Prefix each embedded line with its line number (alias: --numbered)\n"
                 "  --no-dedup Embed a file even when an earlier prompt already emitted it\n",
                 "the shared Options block");
        check(file_options_help("x", true).contains("  -h, --help Show this help message\n"),
              "show_help appends the -h, --help line");
    }

    void test_wrap_file_block() {
        check_eq(wrap_file_block("src/a.cpp", "File src/a.cpp\n\n```cpp\nint a;\n```\n"),
                 "<file name=\"src/a.cpp\">\n"
                 "File src/a.cpp\n\n```cpp\nint a;\n```\n"
                 "</file>\n\n",
                 "file block is wrapped in <file> delimiters");
        check_eq(wrap_file_block("a&\"<>.txt", "body\n\n"),
                 "<file name=\"a&amp;&quot;&lt;&gt;.txt\">\nbody\n</file>\n\n",
                 "attribute characters are escaped and trailing newlines normalized");
        check_eq(wrap_directory_block("src", "Read directory src, entries 1-2\na\nb\n"),
                 "<directory name=\"src\">\nRead directory src, entries 1-2\na\nb\n</directory>\n\n",
                 "directory listings use <directory> delimiters");
    }

    void test_append_file_block() {
        auto const reference =
          [](std::string_view       name,
             std::string_view       header,
             std::string_view       lang,
             std::string_view       content,
             file_options           opts,
             file_attributes const& attrs,
             bool                   api_mode,
             bool                   blank) {
              return render_file_block(
                name,
                header,
                fenced_file_body(lang, number_lines(trim_context(content, opts.head_lines), opts.numbered), blank),
                attrs,
                api_mode);
          };

        struct block_case {
            std::string_view name;
            std::string_view header;
            std::string_view content;
            file_options     opts;
            bool             api_mode;
            bool             blank;
        };

        std::array<block_case, 6> const cases{
          {
           {"a.cpp", "File a.cpp\n\n", "int a;\n", file_options{}, false, true},
           {"a.cpp", "File a.cpp\n\n", "int a;\n", file_options{}, true, true},
           {"a.cpp", "File a.cpp (first 2 lines)\n\n", "1\n2\n3\n", file_options{2}, false, true},
           {"a.cpp", "File a.cpp\n\n", "a\nb\nc", file_options{std::nullopt, true, true}, true, true},
           {"a.cpp", "File a.cpp\n\n", "a\nb\n", file_options{1, true, true}, false, false},
           {"a.cpp", "File a.cpp\n\n", "x", file_options{}, false, false},
           }
        };
        for (auto const& item : cases) {
            file_attributes const attrs{
              {"lines", "1-2"}
            };
            std::string got;
            append_file_block(
              got,
              item.name,
              item.header,
              "cpp",
              item.content,
              item.opts,
              attrs,
              item.api_mode,
              item.blank);
            check_eq(
              got,
              reference(item.name, item.header, "cpp", item.content, item.opts, attrs, item.api_mode, item.blank),
              "append_file_block matches render_file_block");
        }
    }

    void test_render_file_block_modes() {
        check_eq(fenced_file_body("cpp", "int a;\n"),
                 "```cpp\nint a;\n```\n",
                 "fenced body keeps one trailing newline");
        check_eq(fenced_file_body("cpp", "int a;\n", true),
                 "```cpp\nint a;\n\n```\n",
                 "fenced body can keep a blank line before the closing fence");
        check_eq(fenced_file_body("cmake", "x\n", true, "    "),
                 "    ```cmake\nx\n\n    ```\n",
                 "fenced body indents both fences");

        file_attributes const attrs{
          { "lines", "1-2"},
          {"status", "new"},
        };
        check_eq(render_file_block("a.txt", "File a.txt\n\n", "1: a\n2: b\n", attrs, false),
                 "<file name=\"a.txt\">\n"
                 "File a.txt\n\n"
                 "1: a\n2: b\n"
                 "</file>\n\n",
                 "chat mode keeps the inner header and omits attributes");
        check_eq(render_file_block("a.txt", "File a.txt\n\n", "1: a\n2: b\n", attrs, true),
                 "<file name=\"a.txt\" lines=\"1-2\" status=\"new\">\n"
                 "1: a\n2: b\n"
                 "</file>\n\n",
                 "api mode omits the inner header and emits attributes");
        check_eq(
          render_file_block(
            "a&\".txt",
            "File\n",
            "body\n",
            {
              {"symbol", "x&\"y"},
        },
            true),
          "<file name=\"a&amp;&quot;.txt\" symbol=\"x&amp;&quot;y\">\nbody\n</file>\n\n",
          "api attributes are escaped");
        check_eq(
          render_directory_block(
            "src",
            "Read directory src, entries 1-2\n",
            "a\nb\n",
            {
              {"entries", "1-2"},
        },
            true),
          "<directory name=\"src\" entries=\"1-2\">\na\nb\n</directory>\n\n",
          "directory api mode omits the inner header");
    }

} // namespace

int main() {
    test_number_lines();
    test_file_options_or_throw();
    test_is_number_flag();
    test_argument_filtering();
    test_help_helpers();
    test_wrap_file_block();
    test_append_file_block();
    test_render_file_block_modes();

    if (failures != 0) {
        std::println(stderr, "{} embed/args check(s) failed", failures);
        return 1;
    }
    std::println("ok");
    return 0;
}
