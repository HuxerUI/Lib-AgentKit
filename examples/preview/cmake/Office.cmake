function(agentkit_preview_link_office target)
    if (EMSCRIPTEN)
        return()
    endif ()
    if (POLICY CMP0168)
        set(CMAKE_POLICY_DEFAULT_CMP0168 NEW)
    endif ()
    if (TARGET HuxerUI::Office)
        huxerui_use_library(${target} TARGET HuxerUI::Office)
    else ()
        huxerui_use_library(${target}
                TARGET HuxerUI::Office
                URL "https://github.com/HuxerUI/Lib-Office.git"
                COMMIT "fd50370026a034d1eb8a29680f136d47ab4085f2")
    endif ()
    if (NOT HUXERUI_LIBRARY_GRAPH_ONLY)
        target_compile_definitions(${target} PRIVATE AGENTKIT_PREVIEW_HAS_OFFICE=1)
    endif ()
endfunction()
