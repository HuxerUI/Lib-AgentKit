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
                TAG "v0.2.1"
        )
    endif ()
    if (NOT HUXERUI_LIBRARY_GRAPH_ONLY)
        # huxerui_add_library already selects and links HuxerUI::huxerui_static when available.
        # Pinned Lib-PDF releases also link shared HuxerUI::huxerui explicitly, which otherwise pulls
        # huxerui(_debug).dll alongside huxerui_static into desktop executables and splits runtime globals.
        if (TARGET HuxerUI::PDF AND TARGET HuxerUI::huxerui_static)
            get_target_property(agentkit_pdf_target HuxerUI::PDF ALIASED_TARGET)
            if (NOT agentkit_pdf_target)
                set(agentkit_pdf_target HuxerUI::PDF)
            endif ()
            foreach (link_property IN ITEMS LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
                get_property(pdf_links TARGET ${agentkit_pdf_target} PROPERTY ${link_property})
                if (pdf_links)
                    list(REMOVE_ITEM pdf_links HuxerUI::huxerui)
                    set_property(TARGET ${agentkit_pdf_target} PROPERTY ${link_property} ${pdf_links})
                endif ()
            endforeach ()
        endif ()
        target_compile_definitions(${target} PRIVATE AGENTKIT_PREVIEW_HAS_PDF=1)
        if (COMMAND huxerui_pdf_copy_runtime)
            huxerui_pdf_copy_runtime(${target})
        endif ()
    endif ()
endfunction()
