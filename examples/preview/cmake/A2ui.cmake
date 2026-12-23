function(agentkit_preview_link_a2ui target)
    if (TARGET HuxerUI::A2UI)
        huxerui_use_library(${target} TARGET HuxerUI::A2UI)
    else ()
        huxerui_use_library(${target}
                TARGET HuxerUI::A2UI
                URL "https://github.com/HuxerUI/Lib-A2UI.git"
                COMMIT "0b0e40bdf226c6d056857f9a3f1110f9507744ef")
    endif ()
    if (MSVC AND NOT HUXERUI_LIBRARY_GRAPH_ONLY)
        # Lib-A2UI contains UTF-8 literals. Set the source encoding until the pinned release declares it.
        target_compile_options(huxerui_a2ui PRIVATE /utf-8)
    endif ()
endfunction()
