function(agentkit_preview_link_pdf target)
    if (EMSCRIPTEN)
        return()
    endif ()
    if (POLICY CMP0168)
        set(CMAKE_POLICY_DEFAULT_CMP0168 NEW)
    endif ()
    get_filename_component(pdf_sibling
            "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../../../Lib-PDF" ABSOLUTE)
    set(HUXERUI_AGENTKIT_PDF_SOURCE_DIR "" CACHE PATH "Local Lib-PDF source for GanWork")
    if (HUXERUI_AGENTKIT_PDF_SOURCE_DIR)
        huxerui_use_library(${target} TARGET HuxerUI::PDF PATH "${HUXERUI_AGENTKIT_PDF_SOURCE_DIR}")
    elseif (EXISTS "${pdf_sibling}/CMakeLists.txt")
        huxerui_use_library(${target} TARGET HuxerUI::PDF PATH "${pdf_sibling}")
    else ()
        huxerui_use_library(${target}
                TARGET HuxerUI::PDF
                URL "https://github.com/HuxerUI/Lib-PDF.git"
                COMMIT "bf83c9a5a826078de1f17bc05e7dc9fe9ef46118"
        )
    endif ()
    if (NOT HUXERUI_LIBRARY_GRAPH_ONLY)
        target_compile_definitions(${target} PRIVATE AGENTKIT_PREVIEW_HAS_PDF=1)
        if (COMMAND huxerui_pdf_copy_runtime)
            huxerui_pdf_copy_runtime(${target})
        endif ()
    endif ()
endfunction()
