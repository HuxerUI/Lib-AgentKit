function(agentkit_preview_link_office target)
    if (EMSCRIPTEN)
        return()
    endif ()
    if (POLICY CMP0168)
        set(CMAKE_POLICY_DEFAULT_CMP0168 NEW)
    endif ()
    # Prefer local sibling Lib-Print so Lib-Office reuses it without fetching from GitHub.
    if (NOT TARGET HuxerUI::Print)
        get_filename_component(print_sibling
                "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../../../Lib-Print" ABSOLUTE)
        if (EXISTS "${print_sibling}/CMakeLists.txt")
            huxerui_use_library(${target} TARGET HuxerUI::Print PATH "${print_sibling}")
        endif ()
    endif ()

    get_filename_component(office_sibling
            "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../../../Lib-Office" ABSOLUTE)
    set(HUXERUI_AGENTKIT_OFFICE_SOURCE_DIR "" CACHE PATH "Local Lib-Office source for GanWork")
    if (TARGET HuxerUI::Office)
        huxerui_use_library(${target} TARGET HuxerUI::Office)
    elseif (HUXERUI_AGENTKIT_OFFICE_SOURCE_DIR)
        huxerui_use_library(${target} TARGET HuxerUI::Office PATH "${HUXERUI_AGENTKIT_OFFICE_SOURCE_DIR}")
    elseif (EXISTS "${office_sibling}/CMakeLists.txt")
        huxerui_use_library(${target} TARGET HuxerUI::Office PATH "${office_sibling}")
    else ()
        huxerui_use_library(${target}
                TARGET HuxerUI::Office
                URL "https://github.com/HuxerUI/Lib-Office.git"
                COMMIT "ee595538d75969be58bd8817719859b40fe36508")
    endif ()
    if (NOT HUXERUI_LIBRARY_GRAPH_ONLY)
        target_compile_definitions(${target} PRIVATE AGENTKIT_PREVIEW_HAS_OFFICE=1)
    endif ()
endfunction()
