cmake_minimum_required(VERSION 3.20)

# CMake initializes Apple deployment defaults during the first project() call.
# Explicit settings and toolchains retain ownership of their target platform.
if (CMAKE_HOST_APPLE AND (NOT CMAKE_SYSTEM_NAME OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        AND NOT CMAKE_TOOLCHAIN_FILE AND "$ENV{CMAKE_TOOLCHAIN_FILE}" STREQUAL ""
        AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS deployment target")
endif ()

project(agent_kit VERSION 0.1.0 LANGUAGES NONE)

include("${CMAKE_CURRENT_SOURCE_DIR}/HuxerUIProject.cmake")
if (HUXERUI_PROJECT_PLAN_ONLY)
    return()
endif ()

file(GLOB_RECURSE LIBRARY_SOURCE_FILES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cc"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cxx"
)
if (ANDROID)
    file(GLOB_RECURSE LIBRARY_ANDROID_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/android/src/main/cpp/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/android/src/main/cpp/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/android/src/main/cpp/*.cxx"
    )
    list(APPEND LIBRARY_SOURCE_FILES ${LIBRARY_ANDROID_SOURCE_FILES})
endif ()
if (WIN32)
    file(GLOB_RECURSE LIBRARY_WINDOWS_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/src/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/src/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/src/*.cxx"
    )
    list(APPEND LIBRARY_SOURCE_FILES ${LIBRARY_WINDOWS_SOURCE_FILES})
endif ()
if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    file(GLOB_RECURSE LIBRARY_LINUX_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/src/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/src/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/src/*.cxx"
    )
    list(APPEND LIBRARY_SOURCE_FILES ${LIBRARY_LINUX_SOURCE_FILES})
endif ()
if (APPLE AND NOT IOS)
    file(GLOB_RECURSE LIBRARY_MACOS_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/src/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/src/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/src/*.cxx"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/src/*.mm"
    )
    list(APPEND LIBRARY_SOURCE_FILES ${LIBRARY_MACOS_SOURCE_FILES})
endif ()
if (EMSCRIPTEN)
    file(GLOB_RECURSE LIBRARY_WEB_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/web/src/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/web/src/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/web/src/*.cxx"
    )
    list(APPEND LIBRARY_SOURCE_FILES ${LIBRARY_WEB_SOURCE_FILES})
endif ()

set(AGENTKIT_VIEW_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/src/agent_chat.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/markdown_selection.cpp"
)
list(REMOVE_ITEM LIBRARY_SOURCE_FILES ${AGENTKIT_VIEW_SOURCES})
huxerui_add_library(huxerui_agentkit_runtime SOURCES ${LIBRARY_SOURCE_FILES})
add_library(HuxerUI::AgentKitRuntime ALIAS huxerui_agentkit_runtime)

option(HUXERUI_AGENTKIT_BUILD_VIEWS "Build the AgentKit conversation views" ON)
if (HUXERUI_AGENTKIT_BUILD_VIEWS)
    huxerui_add_library(huxerui_agentkit
            SOURCES ${AGENTKIT_VIEW_SOURCES}
            RESOURCES resources
            RESOURCE_NAMESPACE huxerui_agentkit
    )
    add_library(HuxerUI::AgentKit ALIAS huxerui_agentkit)
    huxerui_use_library(huxerui_agentkit TARGET HuxerUI::AgentKitRuntime PUBLIC)

    if (NOT TARGET HuxerUI::Markdown)
        cmake_policy(PUSH)
        if (POLICY CMP0168)
            cmake_policy(SET CMP0168 NEW)
        endif ()
        include(FetchContent)
        # Use a fresh checkout when upgrading from the locally patched dependency.
        FetchContent_Declare(huxerui_markdown
                GIT_REPOSITORY https://github.com/HuxerUI/Lib-Markdown.git
                GIT_TAG 3a004b8fb01adf81e46848d091b09909afd2e81b
        )
        FetchContent_MakeAvailable(huxerui_markdown)
        cmake_policy(POP)
        # huxerui_add_library already selects and links the SDK's static framework.
        # The pinned Markdown CMake also links the shared target explicitly.
        if (TARGET HuxerUI::huxerui_static AND NOT HUXERUI_LIBRARY_GRAPH_ONLY)
            get_target_property(agentkit_markdown_target HuxerUI::Markdown ALIASED_TARGET)
            foreach (link_property IN ITEMS LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
                get_property(markdown_links TARGET ${agentkit_markdown_target} PROPERTY ${link_property})
                list(REMOVE_ITEM markdown_links HuxerUI::huxerui)
                set_property(TARGET ${agentkit_markdown_target} PROPERTY ${link_property} ${markdown_links})
            endforeach ()
        endif ()
    endif ()
    huxerui_use_library(huxerui_agentkit TARGET HuxerUI::Markdown)
    if (NOT TARGET HuxerUI::RichEditor)
        cmake_policy(PUSH)
        if (POLICY CMP0168)
            cmake_policy(SET CMP0168 NEW)
        endif ()
        include(FetchContent)
        FetchContent_Declare(agentkit_richeditor
                GIT_REPOSITORY https://github.com/HuxerUI/Lib-RichEditor.git
                GIT_TAG 28905110529d896d9d9c31bb6e6de56bd61c55bf
        )
        FetchContent_MakeAvailable(agentkit_richeditor)
        cmake_policy(POP)
    endif ()
    huxerui_use_library(huxerui_agentkit TARGET HuxerUI::RichEditor)
    if (MSVC AND TARGET huxerui_richeditor AND NOT HUXERUI_LIBRARY_GRAPH_ONLY)
        target_compile_options(huxerui_richeditor PRIVATE /utf-8)
    endif ()
endif()

if (HUXERUI_LIBRARY_GRAPH_ONLY)
    return()
endif ()

target_include_directories(huxerui_agentkit_runtime PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
        "$<INSTALL_INTERFACE:include>"
)
target_compile_features(huxerui_agentkit_runtime PUBLIC cxx_std_20)
if (MSVC)
    target_compile_options(huxerui_agentkit_runtime PRIVATE /bigobj)
    if (HUXERUI_AGENTKIT_BUILD_VIEWS)
        target_compile_options(huxerui_agentkit PRIVATE /bigobj)
    endif()
endif ()

if (NOT TARGET nlohmann_json::nlohmann_json)
    find_package(nlohmann_json 3.12 QUIET)
endif ()
if (NOT TARGET nlohmann_json::nlohmann_json)
    include(FetchContent)
    if (POLICY CMP0135)
        cmake_policy(SET CMP0135 NEW)
    endif ()
    FetchContent_Declare(nlohmann_json
            URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
            URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
    )
    FetchContent_MakeAvailable(nlohmann_json)
endif ()
target_link_libraries(huxerui_agentkit_runtime PRIVATE nlohmann_json::nlohmann_json)
if (WIN32)
    target_link_libraries(huxerui_agentkit_runtime PRIVATE winhttp)
endif ()
if (HUXERUI_AGENTKIT_BUILD_VIEWS)
    target_link_libraries(huxerui_agentkit PRIVATE nlohmann_json::nlohmann_json)
endif()

option(HUXERUI_AGENTKIT_BUILD_TESTS "Build AgentKit tests" OFF)
option(HUXERUI_AGENTKIT_BUILD_PREVIEW_TESTS "Include the Preview integration tests" ON)
if (HUXERUI_AGENTKIT_BUILD_TESTS)
    if (NOT TARGET HuxerUI::testing)
        find_package(HuxerUI CONFIG REQUIRED COMPONENTS testing PATHS "${HUXERUI_HOME}")
    endif ()
    include(cmake/Testing.cmake)
    agentkit_ensure_catch2()
    include(Catch OPTIONAL)
    enable_testing()
    if (HUXERUI_AGENTKIT_BUILD_VIEWS)
        add_executable(huxerui_agentkit_runtime_tests tests/runtime_test.cpp)
        huxerui_use_library(huxerui_agentkit_runtime_tests TARGET HuxerUI::AgentKit)
        target_link_libraries(huxerui_agentkit_runtime_tests PRIVATE HuxerUI::testing Catch2::Catch2)
        set_property(TARGET huxerui_agentkit_runtime_tests APPEND PROPERTY HUXERUI_RESOURCE_PACKAGE_INPUTS
                "${HUXERUI_BUILTIN_RESOURCE_PACKAGE}")
        target_compile_definitions(huxerui_agentkit_runtime_tests PRIVATE
                AGENTKIT_TEST_RESOURCE_PACKAGE="$<TARGET_PROPERTY:huxerui_agentkit_runtime_tests,HUXERUI_RESOURCE_PACKAGE>")
        add_test(NAME huxerui_agentkit_runtime_tests COMMAND huxerui_agentkit_runtime_tests)
        add_test(NAME huxerui_agentkit_tool_schedule_tests COMMAND huxerui_agentkit_runtime_tests --tool-schedule)
        if (NOT CMAKE_CROSSCOMPILING AND (WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL "Darwin"))
            find_package(Python3 QUIET COMPONENTS Interpreter)
            if (Python3_Interpreter_FOUND)
                target_include_directories(huxerui_agentkit_runtime_tests PRIVATE src)
                target_compile_definitions(huxerui_agentkit_runtime_tests PRIVATE AGENTKIT_TEST_MCP_TRANSPORTS)
                target_link_libraries(huxerui_agentkit_runtime_tests PRIVATE nlohmann_json::nlohmann_json)
                if (MSVC)
                    target_compile_options(huxerui_agentkit_runtime_tests PRIVATE /bigobj)
                endif ()
                add_test(NAME huxerui_agentkit_mcp_http_tests COMMAND "${Python3_EXECUTABLE}"
                        "${CMAKE_CURRENT_SOURCE_DIR}/tests/mcp_http_server.py" $<TARGET_FILE:huxerui_agentkit_runtime_tests>)
                add_test(NAME huxerui_agentkit_mcp_stdio_tests COMMAND "${Python3_EXECUTABLE}"
                        "${CMAKE_CURRENT_SOURCE_DIR}/tests/mcp_stdio_server.py" $<TARGET_FILE:huxerui_agentkit_runtime_tests>)
                set_tests_properties(huxerui_agentkit_mcp_http_tests huxerui_agentkit_mcp_stdio_tests PROPERTIES TIMEOUT 45)
            endif ()
        endif ()
    endif()

    include(cmake/HostSQLite.cmake)
    add_executable(huxerui_agentkit_sqlite_tests
            tests/sqlite_store_test.cpp
            tests/fork_history_test.cpp
    )
    if (MSVC)
        target_compile_options(huxerui_agentkit_sqlite_tests PRIVATE /bigobj)
    endif ()
    target_link_libraries(huxerui_agentkit_sqlite_tests PRIVATE
            HuxerUI::AgentKitRuntime HuxerUI::testing nlohmann_json::nlohmann_json Catch2::Catch2WithMain)
    agentkit_host_use_sqlite_session_store(huxerui_agentkit_sqlite_tests)
    add_test(NAME huxerui_agentkit_sqlite_tests COMMAND huxerui_agentkit_sqlite_tests)

    add_executable(huxerui_agentkit_delegation_tests tests/delegation_test.cpp)
    target_link_libraries(huxerui_agentkit_delegation_tests PRIVATE
            HuxerUI::AgentKitRuntime HuxerUI::testing Catch2::Catch2WithMain)
    agentkit_host_use_sqlite_session_store(huxerui_agentkit_delegation_tests)
    add_test(NAME huxerui_agentkit_delegation_tests COMMAND huxerui_agentkit_delegation_tests)
    set_tests_properties(huxerui_agentkit_delegation_tests PROPERTIES TIMEOUT 45)

    add_executable(huxerui_agentkit_model_tests
            tests/model_protocol_test.cpp
    )
    target_include_directories(huxerui_agentkit_model_tests PRIVATE src)
    target_link_libraries(huxerui_agentkit_model_tests PRIVATE
            HuxerUI::AgentKitRuntime HuxerUI::testing nlohmann_json::nlohmann_json Catch2::Catch2)
    agentkit_host_use_sqlite_session_store(huxerui_agentkit_model_tests)
    add_test(NAME huxerui_agentkit_model_tests COMMAND huxerui_agentkit_model_tests)
endif ()

if (HUXERUI_AGENTKIT_BUILD_TESTS AND HUXERUI_AGENTKIT_BUILD_PREVIEW_TESTS AND HUXERUI_AGENTKIT_BUILD_VIEWS)
    include(examples/preview/cmake/Archive.cmake)
    include(examples/preview/cmake/Pdf.cmake)
    include(examples/preview/cmake/Media.cmake)
    include(examples/preview/cmake/Office.cmake)
    include(cmake/HostTerminal.cmake)
    include(examples/preview/cmake/Skills.cmake)
    include(examples/preview/cmake/A2ui.cmake)
    include(examples/preview/cmake/LinkNavigation.cmake)
    include(examples/preview/cmake/MarkdownImages.cmake)
    include(examples/preview/cmake/CodeEditor.cmake)

    huxerui_add_library(huxerui_agentkit_preview_core
            SOURCES
                examples/preview/src/app.cpp
                examples/preview/src/attachment_imports.cpp
                examples/preview/src/pdf_documents.cpp
                examples/preview/src/office_documents.cpp
                examples/preview/src/imported_skills.cpp
                examples/preview/src/mcp_connections.cpp
                examples/preview/src/mcp_stdio.cpp
                examples/preview/src/mcp_oauth.cpp
                examples/preview/src/mcp_templates.cpp
                examples/preview/src/code_workspace.cpp
                examples/preview/src/code_tools.cpp
                examples/preview/src/code_tests.cpp
                examples/preview/src/code_workflow.cpp
                examples/preview/src/command_allowlist.cpp
                examples/preview/src/code_goal.cpp
                examples/preview/src/design.cpp
                examples/preview/src/design_surface.cpp
                examples/preview/src/design_to_code.cpp
                examples/preview/src/design_view.cpp
                examples/preview/src/fork_review_view.cpp
                examples/preview/src/conversation_collaboration.cpp
                examples/preview/src/git_process.cpp
                examples/preview/src/goal_view.cpp
                examples/preview/src/general_workflow.cpp
                examples/preview/src/link_navigation.cpp
                examples/preview/src/local_files.cpp
                examples/preview/src/host_tools.cpp
                examples/preview/src/ssh_workspace.cpp
                examples/preview/src/ssh_workspace_protocol.cpp
                examples/preview/src/markdown_images.cpp
                examples/preview/src/release_skill.cpp
                examples/preview/src/report_chart.cpp
                examples/preview/src/report_document.cpp
                examples/preview/src/reply_actions.cpp
                examples/preview/src/run_plan.cpp
                examples/preview/src/model_catalog.cpp
                examples/preview/src/run_settings.cpp
                examples/preview/src/preview_settings.cpp
                examples/preview/src/settings_transfer.cpp
                examples/preview/src/project_instructions.cpp
                examples/preview/src/release_workflow.cpp
                examples/preview/src/side_chat.cpp
                examples/preview/src/workbench_panel.cpp
                examples/preview/src/user_memory.cpp
                examples/preview/src/workspace_evidence.cpp
                examples/preview/src/workspace_index.cpp
                examples/preview/src/worktree.cpp
                examples/preview/src/presentation.cpp
                examples/preview/src/presentation_export.cpp
                examples/preview/src/presentation_scene.cpp
                examples/preview/src/presentation_images.cpp
                examples/preview/src/presentation_tools.cpp
                examples/preview/src/presentation_view.cpp
                examples/preview/src/presentation_workflow.cpp
                examples/preview/src/sqlite_store.cpp
            RESOURCES
                examples/preview/resources
            RESOURCE_NAMESPACE
                app
    )
    if (MSVC)
        target_compile_options(huxerui_agentkit_preview_core PRIVATE /bigobj)
    endif ()
    target_include_directories(huxerui_agentkit_preview_core PUBLIC
            "${CMAKE_CURRENT_SOURCE_DIR}/examples/preview/src"
    )
    agentkit_preview_embed_skills(huxerui_agentkit_preview_core)
    huxerui_use_library(huxerui_agentkit_preview_core TARGET HuxerUI::AgentKit PUBLIC)
    agentkit_preview_link_a2ui(huxerui_agentkit_preview_core)
    target_compile_definitions(huxerui_agentkit_preview_core PUBLIC AGENTKIT_PREVIEW_TEST
            AGENTKIT_PREVIEW_CTEST="${CMAKE_CTEST_COMMAND}" AGENTKIT_PREVIEW_CMAKE="${CMAKE_COMMAND}")
    find_program(HUXERUI_AGENTKIT_TEST_BROWSER NAMES chrome chrome.exe chromium chromium-browser msedge msedge.exe
            HINTS "$ENV{ProgramFiles}/Google/Chrome/Application" "$ENV{ProgramW6432}/Google/Chrome/Application"
                  "$ENV{LOCALAPPDATA}/Google/Chrome/Application")
    if (HUXERUI_AGENTKIT_TEST_BROWSER)
        target_compile_definitions(huxerui_agentkit_preview_core PUBLIC
                AGENTKIT_PREVIEW_BROWSER="${HUXERUI_AGENTKIT_TEST_BROWSER}")
    endif ()
    target_link_libraries(huxerui_agentkit_preview_core PUBLIC HuxerUI::Markdown nlohmann_json::nlohmann_json)
    if (WIN32)
        target_link_libraries(huxerui_agentkit_preview_core PUBLIC crypt32 winhttp bcrypt ws2_32 shell32 ole32 sapi)
    endif ()
    agentkit_preview_link_navigation(huxerui_agentkit_preview_core)
    agentkit_preview_link_markdown_images(huxerui_agentkit_preview_core)
    agentkit_host_use_sqlite_session_store(huxerui_agentkit_preview_core)
    agentkit_preview_link_archive(huxerui_agentkit_preview_core)
    agentkit_preview_link_pdf(huxerui_agentkit_preview_core)
    if (TARGET HuxerUI::PDF AND TARGET HuxerUI::huxerui_static)
        get_target_property(agentkit_pdf_target HuxerUI::PDF ALIASED_TARGET)
        if (agentkit_pdf_target)
            foreach (link_property IN ITEMS LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
                get_property(pdf_links TARGET ${agentkit_pdf_target} PROPERTY ${link_property})
                list(REMOVE_ITEM pdf_links HuxerUI::huxerui)
                set_property(TARGET ${agentkit_pdf_target} PROPERTY ${link_property} ${pdf_links})
            endforeach ()
        endif ()
    endif ()
    agentkit_preview_link_media(huxerui_agentkit_preview_core)
    agentkit_preview_link_office(huxerui_agentkit_preview_core)
    agentkit_host_link_terminal(huxerui_agentkit_preview_core)
    agentkit_preview_link_code_editor(huxerui_agentkit_preview_core)

    add_executable(huxerui_agentkit_preview_tests
            tests/preview_test.cpp
            tests/project_instructions_test.cpp
    )
    huxerui_enable_codegen(huxerui_agentkit_preview_tests)
    if (MSVC)
        target_compile_options(huxerui_agentkit_preview_tests PRIVATE /bigobj)
    endif ()
    huxerui_use_library(huxerui_agentkit_preview_tests TARGET huxerui_agentkit_preview_core)
    target_compile_definitions(huxerui_agentkit_preview_tests PRIVATE
            AGENTKIT_TEST_RESOURCE_PACKAGE="$<TARGET_PROPERTY:huxerui_agentkit_preview_tests,HUXERUI_RESOURCE_PACKAGE>")
    # Native acceptance modes load resources from the executable's staged package.
    set_property(TARGET huxerui_agentkit_preview_tests APPEND PROPERTY HUXERUI_RESOURCE_PACKAGE_INPUTS
            "${HUXERUI_BUILTIN_RESOURCE_PACKAGE}")
    target_link_libraries(huxerui_agentkit_preview_tests PRIVATE HuxerUI::testing Catch2::Catch2)
    agentkit_host_use_sqlite_session_store(huxerui_agentkit_preview_tests)
    agentkit_preview_link_archive(huxerui_agentkit_preview_tests)
    agentkit_preview_link_pdf(huxerui_agentkit_preview_tests)
    add_test(NAME huxerui_agentkit_preview_tests COMMAND huxerui_agentkit_preview_tests)
    add_test(NAME huxerui_agentkit_localization_tests COMMAND huxerui_agentkit_preview_tests --localization)
    add_test(NAME huxerui_agentkit_code_turn_activity_tests COMMAND huxerui_agentkit_preview_tests --code-turn-activity)
    add_test(NAME huxerui_agentkit_collaboration_withdrawal_tests COMMAND huxerui_agentkit_preview_tests --collaboration-withdrawal)
    add_test(NAME huxerui_agentkit_workspace_tools_tests COMMAND huxerui_agentkit_preview_tests --workspace-tools)
    add_test(NAME huxerui_agentkit_code_task_plan_tests COMMAND huxerui_agentkit_preview_tests --code-task-plan)
    add_test(NAME huxerui_agentkit_general_task_plan_tests COMMAND huxerui_agentkit_preview_tests --general-task-plan)
    add_test(NAME huxerui_agentkit_code_goal_tests COMMAND huxerui_agentkit_preview_tests --code-goal)
    add_test(NAME huxerui_agentkit_local_files_tests COMMAND huxerui_agentkit_preview_tests --local-files)
    if (HUXERUI_AGENTKIT_TEST_BROWSER)
        add_test(NAME huxerui_agentkit_goal_completion_revision_tests COMMAND huxerui_agentkit_preview_tests --goal-completion-revision)
        add_test(NAME huxerui_agentkit_goal_completion_automatic_tests COMMAND huxerui_agentkit_preview_tests --goal-completion-automatic)
    endif ()
    if (WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_test(NAME huxerui_agentkit_release_test_failure_tests
                COMMAND huxerui_agentkit_preview_tests --release-verification-failure test-failure)
        add_test(NAME huxerui_agentkit_release_missing_screenshot_tests
                COMMAND huxerui_agentkit_preview_tests --release-verification-failure missing-screenshot)
    endif ()
    add_test(NAME huxerui_agentkit_navigation_tests COMMAND huxerui_agentkit_preview_tests --conversation-navigation)
    add_test(NAME huxerui_agentkit_review_approval_tests COMMAND huxerui_agentkit_preview_tests --review-approval)
    add_test(NAME huxerui_agentkit_long_conversation_tests COMMAND huxerui_agentkit_preview_tests --long-conversation)
    add_test(NAME huxerui_agentkit_composer_ime_tests COMMAND huxerui_agentkit_preview_tests --composer-ime)
    if (Python3_Interpreter_FOUND)
        add_test(NAME huxerui_agentkit_markdown_images_tests COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/markdown_image_server.py" $<TARGET_FILE:huxerui_agentkit_preview_tests>)
        if (WIN32)
            add_test(NAME huxerui_agentkit_model_editing_tests COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/model_editing_server.py" $<TARGET_FILE:huxerui_agentkit_preview_tests>)
            add_test(NAME huxerui_agentkit_preview_extensions_tests COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/preview_extensions_server.py" $<TARGET_FILE:huxerui_agentkit_preview_tests>)
            add_test(NAME huxerui_agentkit_ganwork_mcp_stdio_tests COMMAND "${Python3_EXECUTABLE}" -B
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/preview_extensions_server.py" $<TARGET_FILE:huxerui_agentkit_preview_tests> --stdio)
            add_test(NAME huxerui_agentkit_ganwork_mcp_oauth_tests COMMAND "${Python3_EXECUTABLE}" -B
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/preview_extensions_server.py" $<TARGET_FILE:huxerui_agentkit_preview_tests> --oauth)
            add_test(NAME huxerui_agentkit_host_tools_tests COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/host_tools_server.py" $<TARGET_FILE:huxerui_agentkit_preview_tests>)
            add_test(NAME huxerui_agentkit_ssh_workspace_tests COMMAND "${Python3_EXECUTABLE}" -B
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/ssh_workspace_server.py" $<TARGET_FILE:huxerui_agentkit_preview_tests>)
            set_tests_properties(huxerui_agentkit_ssh_workspace_tests PROPERTIES SKIP_RETURN_CODE 77)
            add_test(NAME huxerui_agentkit_tool_auto_review_tests COMMAND "${Python3_EXECUTABLE}" -B
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/tool_auto_review_server.py" $<TARGET_FILE:huxerui_agentkit_preview_tests>)
        endif ()
    endif ()
    add_test(NAME huxerui_agentkit_domain_review_tests COMMAND huxerui_agentkit_preview_tests --domain-review-windows)
    add_test(NAME huxerui_agentkit_code_revert_tests COMMAND huxerui_agentkit_preview_tests --code-revert)
    add_test(NAME huxerui_agentkit_code_revert_recovery_tests COMMAND huxerui_agentkit_preview_tests --code-revert-recovery)
    add_test(NAME huxerui_agentkit_code_failure_tests COMMAND huxerui_agentkit_preview_tests --code-failures)
    add_test(NAME huxerui_agentkit_code_patch_recovery_tests COMMAND huxerui_agentkit_preview_tests --code-patch-recovery)
    add_test(NAME huxerui_agentkit_code_editor_tests COMMAND huxerui_agentkit_preview_tests --code-editor)
    add_test(NAME huxerui_agentkit_code_editor_recovery_tests COMMAND ${CMAKE_COMMAND}
            -DPREVIEW_TEST=$<TARGET_FILE:huxerui_agentkit_preview_tests> -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/code_editor_recovery.cmake)
    add_test(NAME huxerui_agentkit_design_revert_tests COMMAND huxerui_agentkit_preview_tests --design-revert)
    add_test(NAME huxerui_agentkit_fork_review_tests COMMAND huxerui_agentkit_preview_tests --fork-review)
    add_test(NAME huxerui_agentkit_design_adoption_recovery_tests COMMAND huxerui_agentkit_preview_tests --design-adoption-recovery)
    add_test(NAME huxerui_agentkit_ppt_adoption_recovery_tests COMMAND huxerui_agentkit_preview_tests --ppt-adoption-recovery)
    add_test(NAME huxerui_agentkit_ppt_adoption_baseline_tests COMMAND huxerui_agentkit_preview_tests --ppt-adoption-baseline)
    add_test(NAME huxerui_agentkit_presentation_rework_tests COMMAND huxerui_agentkit_preview_tests --presentation-rework)
    add_test(NAME huxerui_agentkit_shared_report_tests COMMAND huxerui_agentkit_preview_tests --shared-reports)
    add_test(NAME huxerui_agentkit_presentation_failure_tests COMMAND huxerui_agentkit_preview_tests --presentation-failures)
    add_test(NAME huxerui_agentkit_side_chat_tests COMMAND huxerui_agentkit_preview_tests --side-chat)
    add_test(NAME huxerui_agentkit_artifact_side_chat_tests COMMAND huxerui_agentkit_preview_tests --artifact-side-chat)
    add_test(NAME huxerui_agentkit_report_chart_tests COMMAND huxerui_agentkit_preview_tests --report-chart)
    add_test(NAME huxerui_agentkit_release_skill_tests COMMAND huxerui_agentkit_preview_tests --release-skill)
    add_test(NAME huxerui_agentkit_run_settings_tests COMMAND huxerui_agentkit_preview_tests --run-settings)
    add_test(NAME huxerui_agentkit_settings_transfer_tests COMMAND huxerui_agentkit_preview_tests --settings-transfer)
    add_test(NAME huxerui_agentkit_pdf_documents_tests COMMAND huxerui_agentkit_preview_tests --pdf-documents)
    add_test(NAME huxerui_agentkit_office_documents_tests COMMAND huxerui_agentkit_preview_tests --office-documents)
    add_test(NAME huxerui_agentkit_m3_workflows_tests COMMAND huxerui_agentkit_preview_tests --m3-workflows)
    add_test(NAME huxerui_agentkit_memory_index_tests COMMAND huxerui_agentkit_preview_tests --memory-index)
    add_test(NAME huxerui_agentkit_p13_p14_tests COMMAND huxerui_agentkit_preview_tests --p13-p14)
    add_test(NAME huxerui_agentkit_p23_pdf_mcp_tests COMMAND huxerui_agentkit_preview_tests --p23-pdf-mcp)
    add_test(NAME huxerui_agentkit_menu_bar_tests COMMAND huxerui_agentkit_preview_tests --menu-bar)
    add_test(NAME huxerui_agentkit_workbench_panels_tests COMMAND huxerui_agentkit_preview_tests --workbench-panels)
    find_package(Git QUIET)
    if (Git_FOUND AND (WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Darwin" OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
        add_test(NAME huxerui_agentkit_worktree_tests COMMAND huxerui_agentkit_preview_tests --worktree)
        add_test(NAME huxerui_agentkit_code_candidate_tests COMMAND huxerui_agentkit_preview_tests --code-candidates)
        add_test(NAME huxerui_agentkit_code_adoption_recovery_tests COMMAND huxerui_agentkit_preview_tests --code-adoption-recovery)
        add_test(NAME huxerui_agentkit_partial_adoption_tests COMMAND huxerui_agentkit_preview_tests --code-adoption-partial)
        add_test(NAME huxerui_agentkit_candidate_recovery_tests COMMAND huxerui_agentkit_preview_tests --candidate-worktree-recovery)
        add_test(NAME huxerui_agentkit_approved_candidate_recovery_tests COMMAND huxerui_agentkit_preview_tests --approved-candidate-recovery)
    endif ()

    add_executable(huxerui_agentkit_ui_tests
            tests/ui/chat_and_session_ui_test.cpp
            tests/ui/workbench_and_files_ui_test.cpp
            tests/ui/settings_and_layout_ui_test.cpp
            tests/ui/artifacts_and_sidechat_ui_test.cpp
    )
    huxerui_enable_codegen(huxerui_agentkit_ui_tests)
    if (MSVC)
        target_compile_options(huxerui_agentkit_ui_tests PRIVATE /bigobj)
    endif ()
    huxerui_use_library(huxerui_agentkit_ui_tests TARGET huxerui_agentkit_preview_core)
    target_compile_definitions(huxerui_agentkit_ui_tests PRIVATE
            AGENTKIT_TEST_RESOURCE_PACKAGE="$<TARGET_PROPERTY:huxerui_agentkit_ui_tests,HUXERUI_RESOURCE_PACKAGE>")
    set_property(TARGET huxerui_agentkit_ui_tests APPEND PROPERTY HUXERUI_RESOURCE_PACKAGE_INPUTS
            "${HUXERUI_BUILTIN_RESOURCE_PACKAGE}")
    target_link_libraries(huxerui_agentkit_ui_tests PRIVATE HuxerUI::testing Catch2::Catch2WithMain)
    if (COMMAND catch_discover_tests)
        catch_discover_tests(huxerui_agentkit_ui_tests TEST_PREFIX "ui::")
    else ()
        add_test(NAME huxerui_agentkit_ui_tests COMMAND huxerui_agentkit_ui_tests)
    endif ()

    add_executable(huxerui_agentkit_presentation_tests
            tests/presentation_test.cpp
            examples/preview/src/presentation.cpp
            examples/preview/src/presentation_scene.cpp
    )
    target_include_directories(huxerui_agentkit_presentation_tests PRIVATE examples/preview/src)
    target_link_libraries(huxerui_agentkit_presentation_tests PRIVATE
            HuxerUI::AgentKit HuxerUI::testing nlohmann_json::nlohmann_json Catch2::Catch2WithMain)
    agentkit_preview_link_archive(huxerui_agentkit_presentation_tests)
    add_test(NAME huxerui_agentkit_presentation_tests COMMAND huxerui_agentkit_presentation_tests)
endif ()
