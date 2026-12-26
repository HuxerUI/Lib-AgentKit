function(agentkit_preview_link_a2ui target)
    if (TARGET HuxerUI::A2UI)
        huxerui_use_library(${target} TARGET HuxerUI::A2UI)
    else ()
        huxerui_use_library(${target}
                TARGET HuxerUI::A2UI
                URL "https://github.com/HuxerUI/Lib-A2UI.git"
                COMMIT "60109745a9c167246aedf608915b2a34dbe652c4")
    endif ()
    if (MSVC AND NOT HUXERUI_LIBRARY_GRAPH_ONLY)
        # Lib-A2UI contains UTF-8 literals. Set the source encoding until the pinned release declares it.
        target_compile_options(huxerui_a2ui PRIVATE /utf-8)
    endif ()
endfunction()
