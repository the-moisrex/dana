# Try find_package first (system-installed), fall back to FetchContent
# This is much faster if packages are already available

# nlohmann_json
find_package(nlohmann_json 3.11 QUIET)
if (NOT nlohmann_json_FOUND)
    include(FetchContent)
    FetchContent_Declare(
        nlohmann_json
        GIT_REPOSITORY https://github.com/nlohmann/json.git
        GIT_TAG v3.11.2
    )
    FetchContent_MakeAvailable(nlohmann_json)
endif()

# cpp-httplib
#find_package(cpp-httplib 0.15 QUIET)
#if (NOT cpp-httplib_FOUND)
#    include(FetchContent)
#    FetchContent_Declare(
#        cpp-httplib
#        GIT_REPOSITORY https://github.com/yhirose/cpp-httplib.git
#        GIT_TAG v0.15.3
#    )
#    FetchContent_MakeAvailable(cpp-httplib)
#endif()

# date (Howard Hinnant's date library)
#find_package(date 3.0 QUIET)
#if (NOT date_FOUND)
#    include(FetchContent)
#    FetchContent_Declare(
#        date
#        GIT_REPOSITORY https://github.com/HowardHinnant/date.git
#        GIT_TAG v3.0.1
#    )
#    FetchContent_MakeAvailable(date)
#endif()

# For benchmarking (Debug only)
#if (CMAKE_BUILD_TYPE STREQUAL "Debug")
#    find_package(benchmark 1.8 QUIET)
#    if (NOT benchmark_FOUND)
#        include(FetchContent)
#        FetchContent_Declare(
#            benchmark
#            GIT_REPOSITORY https://github.com/google/benchmark.git
#            GIT_TAG v1.8.3
#        )
#        FetchContent_MakeAvailable(benchmark)
#    endif()
#endif()


include(FetchContent)

# tree-sitter runtime. Prefer a system install; otherwise fetch the amalgamated
# library source and build it as a PIC static library so it can link into
# dana_lib (a shared library).
find_path(TREE_SITTER_INCLUDE_DIR NAMES tree_sitter/api.h)
find_library(TREE_SITTER_LIBRARY NAMES tree-sitter)
if (TREE_SITTER_INCLUDE_DIR AND TREE_SITTER_LIBRARY)
    add_library(dana_tree_sitter INTERFACE)
    target_include_directories(dana_tree_sitter INTERFACE ${TREE_SITTER_INCLUDE_DIR})
    target_link_libraries(dana_tree_sitter INTERFACE ${TREE_SITTER_LIBRARY})
    set(DANA_TREE_SITTER_INCLUDE_DIRS ${TREE_SITTER_INCLUDE_DIR})
else()
    FetchContent_Declare(
        dana_tree_sitter_src
        URL https://github.com/tree-sitter/tree-sitter/archive/refs/tags/v0.26.9.tar.gz
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SOURCE_SUBDIR no-cmake
    )
    FetchContent_MakeAvailable(dana_tree_sitter_src)
    add_library(dana_tree_sitter STATIC
        "${dana_tree_sitter_src_SOURCE_DIR}/lib/src/lib.c")
    set_target_properties(dana_tree_sitter PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_include_directories(dana_tree_sitter PUBLIC
        "${dana_tree_sitter_src_SOURCE_DIR}/lib/include")
    target_compile_options(dana_tree_sitter PRIVATE -w)
    set(DANA_TREE_SITTER_INCLUDE_DIRS "${dana_tree_sitter_src_SOURCE_DIR}/lib/include")
endif()

# Curated tree-sitter grammars. Each entry is `name|owner/repo|tag`. We only
# populate the grammar repos and compile their generated parser ourselves, so
# their CMake projects never leak install rules or targets into this build.
set(DANA_GRAMMARS
    c|tree-sitter/tree-sitter-c|v0.24.2
    cpp|tree-sitter/tree-sitter-cpp|v0.23.4
    python|tree-sitter/tree-sitter-python|v0.23.6
    javascript|tree-sitter/tree-sitter-javascript|v0.23.1
    json|tree-sitter/tree-sitter-json|v0.24.8
    bash|tree-sitter/tree-sitter-bash|v0.25.1
    rust|tree-sitter/tree-sitter-rust|v0.24.2
    go|tree-sitter/tree-sitter-go|v0.25.0
    diff|tree-sitter-grammars/tree-sitter-diff|v0.2.0
    yaml|tree-sitter-grammars/tree-sitter-yaml|v0.7.2
)

set(DANA_GRAMMAR_TARGETS "")
set(DANA_GRAMMAR_QUERY_DEPS "")
set(DANA_GRAMMAR_QUERY_SPECS "")
foreach(grammar IN LISTS DANA_GRAMMARS)
    string(REPLACE "|" ";" grammar_parts "${grammar}")
    list(GET grammar_parts 0 grammar_name)
    list(GET grammar_parts 1 grammar_repo)
    list(GET grammar_parts 2 grammar_tag)

    FetchContent_Declare(
        dana_ts_${grammar_name}_src
        URL https://github.com/${grammar_repo}/archive/refs/tags/${grammar_tag}.tar.gz
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SOURCE_SUBDIR no-cmake
    )
    FetchContent_MakeAvailable(dana_ts_${grammar_name}_src)
    set(grammar_dir "${dana_ts_${grammar_name}_src_SOURCE_DIR}")

    set(grammar_sources "${grammar_dir}/src/parser.c")
    if (EXISTS "${grammar_dir}/src/scanner.c")
        list(APPEND grammar_sources "${grammar_dir}/src/scanner.c")
    endif()
    if (EXISTS "${grammar_dir}/src/scanner.cc")
        list(APPEND grammar_sources "${grammar_dir}/src/scanner.cc")
    endif()

    add_library(dana_ts_${grammar_name} STATIC ${grammar_sources})
    set_target_properties(dana_ts_${grammar_name} PROPERTIES
        POSITION_INDEPENDENT_CODE ON
        C_STANDARD 11
        C_STANDARD_REQUIRED ON
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON)
    target_include_directories(dana_ts_${grammar_name} PRIVATE
        "${grammar_dir}/src"
        ${DANA_TREE_SITTER_INCLUDE_DIRS})
    # Generated parsers are huge and not ours to lint.
    target_compile_options(dana_ts_${grammar_name} PRIVATE -w)

    list(APPEND DANA_GRAMMAR_TARGETS dana_ts_${grammar_name})
    set(grammar_query "${grammar_dir}/queries/highlights.scm")
    list(APPEND DANA_GRAMMAR_QUERY_DEPS "${grammar_query}")
    list(APPEND DANA_GRAMMAR_QUERY_SPECS "query_${grammar_name}|${grammar_query}")
    set(grammar_tags "${grammar_dir}/queries/tags.scm")
    if (EXISTS "${grammar_tags}")
        list(APPEND DANA_GRAMMAR_QUERY_DEPS "${grammar_tags}")
        list(APPEND DANA_GRAMMAR_QUERY_SPECS "tags_${grammar_name}|${grammar_tags}")
    else()
        list(APPEND DANA_GRAMMAR_QUERY_SPECS "tags_${grammar_name}|-")
    endif()
endforeach()

# libgit2
find_package(libgit2 CONFIG QUIET)
if (NOT libgit2_FOUND)
    include(FetchContent)
    set(BUILD_TESTS OFF CACHE BOOL "Build libgit2 tests" FORCE)
    set(BUILD_CLI OFF CACHE BOOL "Build libgit2 CLI" FORCE)

    FetchContent_Declare(
            libgit2
            GIT_REPOSITORY https://github.com/libgit2/libgit2.git
            GIT_TAG v1.8.4
    )
    FetchContent_MakeAvailable(libgit2)
endif()
