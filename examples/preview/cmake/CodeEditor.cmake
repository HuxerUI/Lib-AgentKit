function(agentkit_preview_link_code_editor target)
    if (TARGET HuxerUI::CodeEditor)
        huxerui_use_library(${target} TARGET HuxerUI::CodeEditor)
    else ()
        huxerui_use_library(${target}
                TARGET HuxerUI::CodeEditor
                URL "https://github.com/HuxerUI/Lib-CodeEditor.git"
                COMMIT "c387116929b67cdef6a0b8ceecbbc006ff6169de")
    endif ()
    if (WIN32 AND NOT HUXERUI_LIBRARY_GRAPH_ONLY)
        target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    endif ()
endfunction()
