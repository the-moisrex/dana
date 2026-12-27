#include "../../core/lsp/edit.hpp"
#include "../../core/lsp/uri.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <print>
#include <string>
#include <utility>
#include <vector>

using dana::lsp::apply_text_edits;
using dana::lsp::apply_workspace_edit;
using dana::lsp::json;
using dana::lsp::offset_for_position;
using dana::lsp::path_to_uri;
using dana::lsp::position;
using dana::lsp::position_for_offset;
using dana::lsp::read_text_file;
using dana::lsp::text_edit;
using dana::lsp::text_range;

namespace {

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    void test_ascii_offset() {
        std::string const text = "alpha\nbeta\ngamma\n";
        check(offset_for_position(text, position{.line = 0, .character = 0}, "utf-16") == 0, "line 0 col 0");
        check(offset_for_position(text, position{.line = 1, .character = 2}, "utf-16") == 8, "line 1 col 2");
        check(offset_for_position(text, position{.line = 2, .character = 5}, "utf-16") == 16, "line 2 col 5");
    }

    void test_utf16_astral() {
        // U+1F600 is two UTF-16 code units but four UTF-8 bytes.
        std::string const text =
          "a\xF0\x9F\x98\x80"
          "b\n";
        check(offset_for_position(text, position{.line = 0, .character = 1}, "utf-16") == 1, "before the emoji");
        check(offset_for_position(text, position{.line = 0, .character = 3}, "utf-16") == 5, "after the emoji");
        check(offset_for_position(text, position{.line = 0, .character = 3}, "utf-8") == 3, "utf-8 counts bytes");
        check(offset_for_position(text, position{.line = 0, .character = 2}, "utf-32") == 5,
              "utf-32 counts code points");
    }

    void test_position_for_offset() {
        std::string const text = "one\ntwo\n";
        auto const        pos  = position_for_offset(text, 5, "utf-16");
        check(pos.line == 1 && pos.character == 1, "offset 5 is line 1 col 1");
    }

    void test_apply_edits() {
        std::string const            original = "hello world\n";
        std::vector<text_edit> const edits{
          text_edit{
                    .range    = text_range{.start = {.line = 0, .character = 0}, .end = {.line = 0, .character = 5}},
                    .new_text = "goodbye",
                    },
          text_edit{
                    .range    = text_range{.start = {.line = 0, .character = 6}, .end = {.line = 0, .character = 11}},
                    .new_text = "there",
                    },
        };
        std::string result;
        std::string error;
        check(apply_text_edits(original, edits, "utf-16", result, error), "disjoint edits apply");
        check(result == "goodbye there\n", "the edits are applied in the right order");
    }

    void test_overlapping_edits_rejected() {
        std::string const            original = "hello\n";
        std::vector<text_edit> const edits{
          text_edit{
                    .range    = text_range{.start = {.line = 0, .character = 0}, .end = {.line = 0, .character = 3}},
                    .new_text = "a",
                    },
          text_edit{
                    .range    = text_range{.start = {.line = 0, .character = 2}, .end = {.line = 0, .character = 4}},
                    .new_text = "b",
                    },
        };
        std::string result;
        std::string error;
        check(!apply_text_edits(original, edits, "utf-16", result, error), "overlapping edits are rejected");
        check(!error.empty(), "the error explains why");
    }

    json make_text_edit(std::size_t line, std::size_t start, std::size_t end, std::string text) {
        return json{
          {  "range", {{"start", {{"line", line}, {"character", start}}}, {"end", {{"line", line}, {"character", end}}}}},
          {"newText",                                                                                    std::move(text)},
        };
    }

    json make_document_change(std::string const& uri, json edits) {
        return json{
          {"textDocument", {{"uri", uri}, {"version", 1}}},
          {       "edits",               std::move(edits)},
        };
    }

    void test_workspace_edit_merges_same_file() {
        auto const      directory = std::filesystem::temp_directory_path() / "dana-lsp-edit-test";
        std::error_code ec;
        std::filesystem::remove_all(directory, ec);
        std::filesystem::create_directories(directory, ec);
        auto const path = directory / "sample.cpp";
        {
            std::ofstream out(path, std::ios::binary);
            out << "alpha beta\n";
        }

        auto const uri = path_to_uri(path);
        json       edit{
          {
           "documentChanges", json::array({
              make_document_change(uri, json::array({make_text_edit(0, 0, 5, "gamma")})),
              make_document_change(uri, json::array({make_text_edit(0, 6, 10, "delta")})),
            }),
           },
        };

        std::string diff;
        std::string error;
        bool        applied = false;
        check(apply_workspace_edit(edit, "utf-16", false, diff, applied, error), "the workspace edit applies");
        check(applied, "the edit reports a change");
        check(read_text_file(path) == "gamma delta\n", "edits for the same file use the original positions");
        check(!diff.empty(), "a diff is produced");

        std::filesystem::remove_all(directory, ec);
    }

    void test_workspace_edit_dry_run() {
        auto const      directory = std::filesystem::temp_directory_path() / "dana-lsp-edit-dry-run";
        std::error_code ec;
        std::filesystem::remove_all(directory, ec);
        std::filesystem::create_directories(directory, ec);
        auto const path = directory / "sample.cpp";
        {
            std::ofstream out(path, std::ios::binary);
            out << "alpha\n";
        }

        json edit{
          {"changes", {{path_to_uri(path), json::array({make_text_edit(0, 0, 5, "omega")})}}},
        };

        std::string diff;
        std::string error;
        bool        applied = false;
        check(apply_workspace_edit(edit, "utf-16", true, diff, applied, error), "the dry run succeeds");
        check(applied, "the dry run reports a change");
        check(read_text_file(path) == "alpha\n", "the dry run leaves the file untouched");
        check(diff.contains("omega"), "the diff shows the new text");

        std::filesystem::remove_all(directory, ec);
    }

} // namespace

int main() {
    test_ascii_offset();
    test_utf16_astral();
    test_position_for_offset();
    test_apply_edits();
    test_overlapping_edits_rejected();
    test_workspace_edit_merges_same_file();
    test_workspace_edit_dry_run();
    if (failures != 0) {
        std::println(stderr, "{} failure(s)", failures);
        return 1;
    }
    return 0;
}
