function(agentkit_preview_link_a2ui target)
    huxerui_use_library(${target}
            TARGET HuxerUI::A2UI
            URL "https://github.com/HuxerUI/Lib-A2UI.git"
            COMMIT "96e55422732c90343216b56712dbc1798a23b0ca")
    if (MSVC AND NOT HUXERUI_LIBRARY_GRAPH_ONLY)
        # Lib-A2UI contains UTF-8 literals. Set the source encoding until the pinned release declares it.
        target_compile_options(huxerui_a2ui PRIVATE /utf-8)
    endif ()
endfunction()
