# Unit tests located in unit/
file(GLOB UNIT_TEST_SRCS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/unit/test_*.cpp")

foreach(test_src IN LISTS UNIT_TEST_SRCS)
    get_filename_component(test_name ${test_src} NAME_WE)
    add_executable(${test_name} ${test_src})
    target_link_libraries(${test_name} PRIVATE dana_lib)
    target_include_directories(${test_name} PRIVATE ${CMAKE_SOURCE_DIR})
    if (DANA_COMPILER_HAS_REFLECTION)
        target_compile_options(${test_name} PRIVATE -freflection)
    endif()
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()

# TUI unit tests link the isolated TUI library, not the engine.
file(GLOB TUI_TEST_SRCS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/unit/tui_test_*.cpp")
foreach(test_src IN LISTS TUI_TEST_SRCS)
    get_filename_component(test_name ${test_src} NAME_WE)
    add_executable(${test_name} ${test_src})
    target_link_libraries(${test_name} PRIVATE dana_tui_lib)
    target_include_directories(${test_name} PRIVATE ${CMAKE_SOURCE_DIR})
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()

# Integration/shell tests
add_test(NAME ai_native
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_ai_native.sh
        $<TARGET_FILE:prompt> $<TARGET_FILE:ai.cli>)

add_test(NAME ai_sink
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_ai_sink.sh
        $<TARGET_FILE:prompt>)

add_test(NAME ai_reply
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_ai_reply.sh
        $<TARGET_FILE:prompt>)

add_test(NAME handoff
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_handoff.sh
        $<TARGET_FILE:prompt>)

add_test(NAME ai_debate_sink
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_ai_debate_sink.sh
        $<TARGET_FILE:prompt>)

add_test(NAME mcp
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_mcp.sh
        $<TARGET_FILE:prompt>)

add_test(NAME acp
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_acp.sh
        $<TARGET_FILE:prompt>)

add_test(NAME session_commands
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_session.sh
        $<TARGET_FILE:prompt>)

add_test(NAME tse_cache
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_tse_cache.sh
        $<TARGET_FILE:prompt>)

add_test(NAME lsp
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_lsp.sh
        $<TARGET_FILE:prompt>)

add_test(NAME lsp_fallback
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_lsp_fallback.sh
        $<TARGET_FILE:prompt>)

add_test(NAME skill
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_skill.sh
        $<TARGET_FILE:prompt>)

add_test(NAME commit_apply
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_commit_apply.sh
        $<TARGET_FILE:prompt>)

add_test(NAME file_filter
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_file_filter.sh
        $<TARGET_FILE:prompt>)

add_test(NAME file_framing
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_file_framing.sh
        $<TARGET_FILE:prompt>)

add_test(NAME change_filters
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_change_filters.sh
        $<TARGET_FILE:prompt>)

add_test(NAME exec_help
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_exec_help.sh
        $<TARGET_FILE:prompt>)

add_test(NAME yt
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_yt.sh
        $<TARGET_FILE:prompt>)

add_test(NAME cpp_core
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_cpp_core.sh
        $<TARGET_FILE:prompt>)

add_test(NAME catalog
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/integration/test_catalog.sh
        $<TARGET_FILE:prompt>)

# Environment setup for all tests
get_property(_prompt_tests DIRECTORY PROPERTY TESTS)
if(_prompt_tests)
    set_tests_properties(${_prompt_tests} PROPERTIES
            ENVIRONMENT "PROMPT_HISTORY_DIR=${CMAKE_CURRENT_BINARY_DIR}/history;PROMPT_FUNCS=")
endif()
