cmake_minimum_required(VERSION 3.28)

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" PROMPT_VERSION)
string(STRIP "${PROMPT_VERSION}" PROMPT_VERSION)

project(dana VERSION ${PROMPT_VERSION} LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)

# The project does not use C++ modules; scanning every TU for module
# dependencies adds compile overhead and disables unity builds.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    set(IS_GCC TRUE)
    set(IS_CLANG FALSE)
elseif (CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    set(IS_GCC FALSE)
    set(IS_CLANG TRUE)
endif()

# P2996 reflection is available on GCC 16 behind -freflection; Clang does not
# implement it yet. Probe instead of keying on the compiler id so a future
# Clang that supports it turns on automatically.
include(CheckCXXSourceCompiles)
set(CMAKE_REQUIRED_FLAGS "-freflection")
check_cxx_source_compiles("
#include <meta>
struct probe { int value; };
constexpr auto reflected = ^^probe;
static_assert(std::meta::is_type(reflected));
int main() { return 0; }
" DANA_COMPILER_HAS_REFLECTION)
unset(CMAKE_REQUIRED_FLAGS)
if (DANA_COMPILER_HAS_REFLECTION)
    message(STATUS "C++26 reflection enabled (-freflection)")
endif()

option(DANA_ENABLE_ASAN "Build with AddressSanitizer" OFF)
option(DANA_BUILD_TESTS "Build unit and integration tests" OFF)
option(DANA_UNITY_BUILD "Compile dana_lib with unity (batch) builds" OFF)
option(DANA_FULL_PCH "Include project headers in the precompiled header (faster clean builds, slower incremental)" OFF)
option(DANA_USE_CCACHE "Use ccache as the compiler launcher when available" ON)

if (DANA_USE_CCACHE AND NOT CMAKE_CXX_COMPILER_LAUNCHER)
    find_program(DANA_CCACHE_PROGRAM NAMES ccache sccache)
    if (DANA_CCACHE_PROGRAM)
        set(CMAKE_CXX_COMPILER_LAUNCHER "${DANA_CCACHE_PROGRAM}")
        message(STATUS "Using compiler launcher: ${DANA_CCACHE_PROGRAM}")
    endif()
endif()

if (CMAKE_BUILD_TYPE STREQUAL "Debug")
    if (IS_GCC)
        set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} -g -Wall -Wpedantic -Wextra -Wconversion -Wshadow")
    elseif (IS_CLANG)
        set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} -g -Wall -Wpedantic -Wextra -Wconversion -Wshadow -fno-omit-frame-pointer")
    endif()
endif()

if (DANA_ENABLE_ASAN)
    add_compile_options(-fsanitize=address)
    add_link_options(-fsanitize=address)
endif()

include(GNUInstallDirs)

# Always: clangd and the code-spanning tools read the build directory.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(cmake/import.cmake)

file(GLOB TOOL_SRCS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tools/*.cpp")
# One file per extractor (`extract/extractors/<name>.cpp`), each self-registering like
# a prompt; the grammar, plan and runner live in `runtime/extract.{hpp,cpp}`.
file(GLOB_RECURSE EXTRACT_SRCS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/extract/*.cpp")
# One file per compressor (`compress/<name>.cpp`), each self-registering via
# `compress::register_compressor`; the registry, the fenced-region scanner and
# the planner live in `compress/compress.{hpp,cpp}`.
file(GLOB_RECURSE COMPRESS_SRCS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/compress/*.cpp")
# The native AI engine (`ai/`): transport, providers, state and the shared CLI.
file(GLOB_RECURSE AI_SRCS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/ai/*.cpp")
# Native ports of the old `~/cmd/bin` helpers used by prompts and the AI engine.
file(GLOB_RECURSE TOOLKIT_SRCS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/toolkit/*.cpp")
# The C++ Core Guidelines indexer and snippet analyzer behind `.cpp.core`.
file(GLOB_RECURSE CPP_CORE_SRCS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cpp/*.cpp")
# The MCP server/client (external tool integration).
file(GLOB_RECURSE MCP_SRCS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/mcp/*.cpp")
# The ACP agent/client (external agent/editor integration).
file(GLOB_RECURSE ACP_SRCS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/acp/*.cpp")
# The agent layer: stateful controllers that own the agentic loop.
file(GLOB_RECURSE AGENT_SRCS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/agents/*.cpp")

# The `new` prompt embeds the runtime/SDK headers and an example prompt.
set(TOOL_ASSETS
        tool_registry_hpp|runtime/tool_registry.hpp
        stage_hpp|runtime/stage.hpp
        facts_hpp|runtime/facts.hpp
        file_scope_hpp|runtime/file_scope.hpp
        chain_state_hpp|runtime/chain_state.hpp
        errors_hpp|runtime/errors.hpp
        embed_hpp|runtime/embed.hpp
        args_hpp|runtime/args.hpp
        completion_hpp|runtime/completion.hpp
        sink_types_hpp|runtime/sink_types.hpp
        sink_hpp|runtime/sink.hpp
        process_hpp|core/process.hpp
        fs_hpp|core/fs.hpp
        example_fix_cpp|tools/fix.cpp
)
set(TOOL_ASSET_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
set(TOOL_ASSET_HPP ${TOOL_ASSET_DIR}/tool_assets.hpp)
set(TOOL_ASSET_DEPS ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed-assets.cmake)
foreach(asset IN LISTS TOOL_ASSETS)
    string(FIND "${asset}" "|" bar)
    math(EXPR asset_start "${bar} + 1")
    string(SUBSTRING "${asset}" ${asset_start} -1 asset_relpath)
    list(APPEND TOOL_ASSET_DEPS "${CMAKE_CURRENT_SOURCE_DIR}/${asset_relpath}")
endforeach()
add_custom_command(
        OUTPUT ${TOOL_ASSET_HPP}
        COMMAND ${CMAKE_COMMAND}
        "-DASSET_OUT=${TOOL_ASSET_HPP}"
        "-DASSET_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DASSET_FILES=${TOOL_ASSETS}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed-assets.cmake"
        DEPENDS ${TOOL_ASSET_DEPS}
        VERBATIM
)

# Tree-sitter highlight queries are embedded as raw strings so the syntax
# layer never reads grammar sources at run time.
set(SYNTAX_QUERY_LIST "${TOOL_ASSET_DIR}/syntax_queries.list")
set(SYNTAX_QUERY_HPP "${TOOL_ASSET_DIR}/syntax_queries.hpp")
set(SYNTAX_QUERY_LIST_CONTENT "")
foreach(query_spec IN LISTS DANA_GRAMMAR_QUERY_SPECS)
    string(APPEND SYNTAX_QUERY_LIST_CONTENT "${query_spec}\n")
endforeach()
file(GENERATE OUTPUT "${SYNTAX_QUERY_LIST}" CONTENT "${SYNTAX_QUERY_LIST_CONTENT}")
add_custom_command(
        OUTPUT ${SYNTAX_QUERY_HPP}
        COMMAND ${CMAKE_COMMAND}
        "-DQUERY_OUT=${SYNTAX_QUERY_HPP}"
        "-DQUERY_LIST=${SYNTAX_QUERY_LIST}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed-queries.cmake"
        DEPENDS ${SYNTAX_QUERY_LIST} ${DANA_GRAMMAR_QUERY_DEPS} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed-queries.cmake"
        VERBATIM
)

# Shared library for all internal components. Every executable links it, so the
# engine (prompts, AI, MCP, ACP, extractors, compressors) lives in one copy on
# disk and in memory. Prompt registration still happens at static-init time when
# the library is loaded; the executables reference its symbols, so it is never
# dropped by `--as-needed`.
add_library(dana_lib SHARED
        core/clipboard.cpp
        core/config.cpp
        core/env.cpp
        core/fs.cpp
        core/fuzzy.cpp
        core/git.cpp
        core/glob.cpp
        core/lsp/broker.cpp
        core/lsp/broker_client.cpp
        core/lsp/client.cpp
        core/lsp/config.cpp
        core/lsp/edit.cpp
        core/lsp/operations.cpp
        core/lsp/protocol.cpp
        core/lsp/session.cpp
        core/lsp/transport.cpp
        core/lsp/uri.cpp
        core/process.cpp
        core/sanitize.cpp
        core/state.cpp
        core/strings.cpp
        core/environment.cpp
        syntax/language.cpp
        syntax/highlight.cpp
        syntax/parser.cpp
        syntax/symbols.cpp
        runtime/access.cpp
        runtime/agent.cpp
        runtime/alias.cpp
        runtime/args.cpp
        runtime/catalog_snapshot.cpp
        runtime/chain_runner.cpp
        runtime/chain_session.cpp
        runtime/chain_state.cpp
        runtime/chaining.cpp
        runtime/background.cpp
        runtime/batch_executor.cpp
        runtime/async_process.cpp
        runtime/cancel.cpp
        runtime/completion.cpp
        runtime/basic_context.cpp
        runtime/diagnostics.cpp
        runtime/embed.cpp
        runtime/executor.cpp
        runtime/extract.cpp
        runtime/facts.cpp
        runtime/file_filter.cpp
        runtime/file_scope.cpp
        runtime/finalize.cpp
        runtime/function.cpp
        runtime/history.cpp
        runtime/hook_registry.cpp
        runtime/invoke.cpp
        runtime/json_schema.cpp
        runtime/line_completion.cpp
        runtime/permission.cpp
        runtime/policy.cpp
        runtime/project.cpp
        runtime/prompt_file.cpp
        runtime/tool_registry.cpp
        runtime/question.cpp
        runtime/schema.cpp
        runtime/schema_normalize.cpp
        runtime/signals.cpp
        runtime/sink.cpp
        runtime/stage.cpp
        runtime/step_boundary.cpp
        runtime/stash.cpp
        runtime/terminal.cpp
        runtime/title.cpp
        runtime/tool_call.cpp
        runtime/tool_exec.cpp
        runtime/tool_result.cpp
        runtime/wire.cpp
        ${EXTRACT_SRCS}
        ${COMPRESS_SRCS}
        ${AI_SRCS}
        ${TOOLKIT_SRCS}
        ${CPP_CORE_SRCS}
        ${MCP_SRCS}
        ${ACP_SRCS}
        ${AGENT_SRCS}
        ${TOOL_SRCS}
)
target_sources(dana_lib PRIVATE ${TOOL_ASSET_HPP} ${SYNTAX_QUERY_HPP})
set_target_properties(dana_lib PROPERTIES OUTPUT_NAME dana)

if (DANA_UNITY_BUILD)
    # tools/, ai/, toolkit/ and core/lsp/ define file-local helpers in anonymous
    # namespaces that collide when concatenated; keep them as separate TUs and
    # batch the rest of the engine.
    file(GLOB_RECURSE DANA_UNITY_EXCLUDE_SRCS CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/core/lsp/*.cpp")
    list(APPEND DANA_UNITY_EXCLUDE_SRCS ${TOOL_SRCS} ${AI_SRCS} ${TOOLKIT_SRCS})
    set_source_files_properties(${DANA_UNITY_EXCLUDE_SRCS}
            PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON)
    set_target_properties(dana_lib PROPERTIES
            UNITY_BUILD ON
            UNITY_BUILD_BATCH_SIZE 8)
endif()

# The standard library and nlohmann headers are the dominant parse cost; every
# translation unit in the engine shares them, so precompile them once per build.
target_precompile_headers(dana_lib PRIVATE
        <algorithm>
        <array>
        <chrono>
        <cstddef>
        <cstdint>
        <filesystem>
        <format>
        <fstream>
        <functional>
        <iostream>
        <map>
        <memory>
        <optional>
        <print>
        <ranges>
        <set>
        <span>
        <sstream>
        <string>
        <string_view>
        <unordered_map>
        <unordered_set>
        <utility>
        <vector>
        <nlohmann/json.hpp>
)

# Project headers change frequently; including them in the PCH makes every edit
# rebuild the whole engine. Enable this only for clean/CI builds.
if (DANA_FULL_PCH)
    target_precompile_headers(dana_lib PRIVATE
            "runtime/tool_descriptor.hpp"
            "runtime/tool_call.hpp"
    )
endif()

target_compile_features(dana_lib PUBLIC cxx_std_26)
if (DANA_COMPILER_HAS_REFLECTION)
    # GCC 16's -freflection crashes when combined with a PCH, so only the TUs
    # that instantiate reflected component types opt into the flag.
    set_source_files_properties(
            tools/list.cpp
            PROPERTIES COMPILE_OPTIONS "-freflection")
endif()
target_include_directories(dana_lib PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${TOOL_ASSET_DIR}
)
target_link_libraries(dana_lib PUBLIC
        nlohmann_json::nlohmann_json
        libgit2::libgit2package
        dana_tree_sitter
        ${DANA_GRAMMAR_TARGETS}
)

# Browser session support: SQLite cookie/storage databases, AES decryption and
# zlib-compressed LevelDB blocks.
find_library(PROMPT_SQLITE3_LIBRARY NAMES sqlite3)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
find_package(ZLIB REQUIRED)
if (PROMPT_SQLITE3_LIBRARY)
    target_link_libraries(dana_lib PUBLIC ${PROMPT_SQLITE3_LIBRARY})
else()
    message(WARNING "sqlite3 not found: browser session extraction will not build")
endif()
target_link_libraries(dana_lib PUBLIC OpenSSL::Crypto ZLIB::ZLIB)

# Curl integration for AI engine
find_path(PROMPT_CURL_INCLUDE_DIR NAMES curl/curl.h)
find_library(PROMPT_CURL_IMPERSONATE_LIBRARY NAMES curl-impersonate)
find_library(PROMPT_CURL_LIBRARY NAMES curl)
if (PROMPT_CURL_IMPERSONATE_LIBRARY AND PROMPT_CURL_INCLUDE_DIR)
    target_include_directories(dana_lib PUBLIC ${PROMPT_CURL_INCLUDE_DIR})
    target_link_libraries(dana_lib PUBLIC ${PROMPT_CURL_IMPERSONATE_LIBRARY})
    target_compile_definitions(dana_lib PUBLIC PROMPT_HAVE_CURL_IMPERSONATE=1)
elseif (PROMPT_CURL_LIBRARY AND PROMPT_CURL_INCLUDE_DIR)
    target_include_directories(dana_lib PUBLIC ${PROMPT_CURL_INCLUDE_DIR})
    target_link_libraries(dana_lib PUBLIC ${PROMPT_CURL_LIBRARY})
else()
    message(WARNING "libcurl not found: the native ai.* providers will not build")
endif()

# libclang gives `.cpp.core` a real C++ token stream (comments and literals are
# skipped, inactive preprocessor ranges are ignored). It is optional: without the
# development package the small fallback scanner keeps the prompt working.
find_path(PROMPT_CLANG_INCLUDE_DIR NAMES clang-c/Index.h)
find_library(PROMPT_CLANG_LIBRARY NAMES clang libclang)
if (PROMPT_CLANG_INCLUDE_DIR AND PROMPT_CLANG_LIBRARY)
    target_include_directories(dana_lib PUBLIC ${PROMPT_CLANG_INCLUDE_DIR})
    target_link_libraries(dana_lib PUBLIC ${PROMPT_CLANG_LIBRARY})
    target_compile_definitions(dana_lib PUBLIC PROMPT_HAVE_LIBCLANG=1)
else()
    message(STATUS "libclang not found: .cpp.core uses its fallback tokenizer")
endif()

add_executable(prompt app/prompt/main.cpp)
target_link_libraries(prompt PRIVATE dana_lib)
target_compile_definitions(prompt PRIVATE PROMPT_VERSION="${PROMPT_VERSION}")

# The TUI is its own executable, but it links the shared engine library like the
# other binaries (it uses core helpers such as `fs::short_path`). It still talks
# to `prompt --acp-agent` over stdio for the actual session.
file(GLOB_RECURSE TUI_SRCS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tui/*.cpp")
list(REMOVE_ITEM TUI_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/tui/main.cpp")
add_library(dana_tui_lib OBJECT ${TUI_SRCS})
target_link_libraries(dana_tui_lib PUBLIC dana_lib)
target_compile_definitions(dana_tui_lib PUBLIC PROMPT_VERSION="${PROMPT_VERSION}")

add_executable(dana-tui tui/main.cpp)
target_link_libraries(dana-tui PRIVATE dana_tui_lib)
target_compile_definitions(dana-tui PRIVATE PROMPT_VERSION="${PROMPT_VERSION}")

add_executable(md.extract app/md-extract/main.cpp)
target_link_libraries(md.extract PRIVATE dana_lib)

add_executable(ai.cli app/ai/main.cpp)
target_link_libraries(ai.cli PRIVATE dana_lib)

if (DANA_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# The shared engine library is installed next to the binaries, and every
# executable gets an $ORIGIN-relative RPATH so it finds libdana.so without
# LD_LIBRARY_PATH.
set(DANA_EXECUTABLES prompt md.extract ai.cli dana-tui)
set_target_properties(${DANA_EXECUTABLES} PROPERTIES
        INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")

install(TARGETS dana_lib
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        COMPONENT prompt)
install(TARGETS ${DANA_EXECUTABLES}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        COMPONENT prompt)

set(PROMPT_AI_COMMANDS
        ai.lms ai.openai ai.openrouter ai.claude ai.kimi ai.perplexity ai.avalai ai.gemini ai.dseek ai.chatgpt ai.grok
        ai.gap ai.debate ai.keys
        chat.claude chat.kimi chat.perplexity chat.avalai chat.gemini chat.dseek chat.chatgpt chat.grok chat.gap)
install(CODE "
    foreach(command IN ITEMS ${PROMPT_AI_COMMANDS})
        execute_process(COMMAND \"${CMAKE_COMMAND}\" -E create_symlink ai.cli
            \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_BINDIR}/\${command}\")
    endforeach()
" COMPONENT prompt)
