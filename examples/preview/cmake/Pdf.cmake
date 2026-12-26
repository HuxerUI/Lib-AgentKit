function(agentkit_preview_link_pdf target)
    if (EMSCRIPTEN)
        return()
    endif ()
    if (POLICY CMP0168)
        set(CMAKE_POLICY_DEFAULT_CMP0168 NEW)
    endif ()
    if (TARGET HuxerUI::PDF)
        huxerui_use_library(${target} TARGET HuxerUI::PDF)
    else ()
        huxerui_use_library(${target}
                TARGET HuxerUI::PDF
                URL "https://github.com/HuxerUI/Lib-PDF.git"
                COMMIT "30b1764ad96915a055963a9a73b4cde33d246abe"
        )
    endif ()
    if (NOT HUXERUI_LIBRARY_GRAPH_ONLY)
        target_compile_definitions(${target} PRIVATE AGENTKIT_PREVIEW_HAS_PDF=1)
        if (COMMAND huxerui_pdf_copy_runtime)
            huxerui_pdf_copy_runtime(${target})
        endif ()
    endif ()
endfunction()
