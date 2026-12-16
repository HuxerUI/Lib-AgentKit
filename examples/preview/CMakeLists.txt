cmake_minimum_required(VERSION 3.20)

# CMake initializes Apple deployment defaults during the first project() call.
# Explicit settings and toolchains retain ownership of their target platform.
if (CMAKE_HOST_APPLE AND (NOT CMAKE_SYSTEM_NAME OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        AND NOT CMAKE_TOOLCHAIN_FILE AND "$ENV{CMAKE_TOOLCHAIN_FILE}" STREQUAL ""
        AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS deployment target")
endif ()

project(ganwork VERSION 0.1.0 LANGUAGES NONE)

include("${CMAKE_CURRENT_SOURCE_DIR}/HuxerUIProject.cmake")

file(GLOB_RECURSE APP_SOURCE_FILES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cc"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cxx"
)
if (EMSCRIPTEN)
    list(REMOVE_ITEM APP_SOURCE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/src/sqlite_store.cpp")
else ()
    list(REMOVE_ITEM APP_SOURCE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/src/browser_store.cpp")
endif ()
if (WIN32)
    file(GLOB APP_PLATFORM_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/*.cxx"
    )
    list(APPEND APP_SOURCE_FILES ${APP_PLATFORM_SOURCE_FILES})
elseif (APPLE AND NOT IOS)
    file(GLOB APP_PLATFORM_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/*.cxx"
    )
    list(APPEND APP_SOURCE_FILES ${APP_PLATFORM_SOURCE_FILES})
elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    file(GLOB APP_PLATFORM_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/*.cxx"
    )
    list(APPEND APP_SOURCE_FILES ${APP_PLATFORM_SOURCE_FILES})
endif ()

huxerui_add_app(ganwork
        SOURCES
            ${APP_SOURCE_FILES}
        BUNDLE_NAME
            "GanWork"
        BUNDLE_IDENTIFIER
            "org.huxerui.ganwork"
)
huxerui_add_resources(ganwork
        ROOT resources
        NAMESPACE app
)

huxerui_configure_project_app(ganwork)

huxerui_use_library(ganwork
        TARGET HuxerUI::AgentKit
        PATH "${CMAKE_CURRENT_SOURCE_DIR}/../.."
)
include(cmake/A2ui.cmake)
agentkit_preview_link_a2ui(ganwork)
if (NOT HUXERUI_LIBRARY_GRAPH_ONLY)
    target_link_libraries(ganwork PRIVATE HuxerUI::Markdown nlohmann_json::nlohmann_json)
    if (WIN32)
        target_link_libraries(ganwork PRIVATE crypt32 winhttp bcrypt ws2_32 shell32 ole32 sapi)
    endif ()
    include(cmake/LinkNavigation.cmake)
    agentkit_preview_link_navigation(ganwork)
    include(cmake/MarkdownImages.cmake)
    agentkit_preview_link_markdown_images(ganwork)
    if (MSVC)
        target_compile_options(ganwork PRIVATE /bigobj)
    endif ()
    include(cmake/Skills.cmake)
    agentkit_preview_embed_skills(ganwork)
endif ()
if (EMSCRIPTEN)
    if (NOT HUXERUI_LIBRARY_GRAPH_ONLY)
        target_include_directories(ganwork PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../support")
    endif ()
else ()
    include(../../cmake/HostSQLite.cmake)
    agentkit_host_use_sqlite_session_store(ganwork)
endif ()
include(cmake/Archive.cmake)
agentkit_preview_link_archive(ganwork)
include(cmake/Pdf.cmake)
agentkit_preview_link_pdf(ganwork)
include(cmake/Media.cmake)
agentkit_preview_link_media(ganwork)
include(cmake/Office.cmake)
agentkit_preview_link_office(ganwork)
include(../../cmake/HostTerminal.cmake)
agentkit_host_link_terminal(ganwork)
include(cmake/CodeEditor.cmake)
agentkit_preview_link_code_editor(ganwork)
