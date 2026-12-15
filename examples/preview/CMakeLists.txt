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
if (HUXERUI_PROJECT_PLAN_ONLY)
    return()
endif ()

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
if (NOT HUXERUI_LIBRARY_GRAPH_ONLY)
    if (WIN32)
        list(APPEND APP_SOURCE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/main.cpp")
    elseif (APPLE AND NOT IOS)
        list(APPEND APP_SOURCE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/main.cpp")
    elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
        list(APPEND APP_SOURCE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/main.cpp")
    endif ()
endif ()

huxerui_add_app(ganwork
        SOURCES
            ${APP_SOURCE_FILES}
        RESOURCES
            resources
        RESOURCE_NAMESPACE
            app
        ${HUXERUI_APP_RESOURCE_OUTPUT_ARGUMENTS}
        BUNDLE_NAME
            "GanWork"
        BUNDLE_IDENTIFIER
            "org.huxerui.ganwork"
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

# Guard against any transitive library explicitly linking shared HuxerUI::huxerui into a static-framework app.
if (TARGET HuxerUI::huxerui_static AND NOT HUXERUI_LIBRARY_GRAPH_ONLY)
    foreach (_hux_lib IN ITEMS
            HuxerUI::AgentKit HuxerUI::AgentKitRuntime HuxerUI::Markdown HuxerUI::RichEditor
            HuxerUI::A2UI HuxerUI::PDF HuxerUI::Charts HuxerUI::Office HuxerUI::Media
            HuxerUI::Archive HuxerUI::Print HuxerUI::Terminal HuxerUI::CodeEditor HuxerUI::SQLite)
        if (TARGET ${_hux_lib})
            get_target_property(_hux_real ${_hux_lib} ALIASED_TARGET)
            if (NOT _hux_real)
                set(_hux_real ${_hux_lib})
            endif ()
            get_target_property(_hux_imported ${_hux_real} IMPORTED)
            if (NOT _hux_imported)
                foreach (_hux_prop IN ITEMS LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
                    get_property(_hux_links TARGET ${_hux_real} PROPERTY ${_hux_prop})
                    if (_hux_links)
                        list(REMOVE_ITEM _hux_links HuxerUI::huxerui)
                        set_property(TARGET ${_hux_real} PROPERTY ${_hux_prop} ${_hux_links})
                    endif ()
                endforeach ()
            endif ()
        endif ()
    endforeach ()
endif ()
