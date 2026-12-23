function(agentkit_preview_link_media target)
    if (EMSCRIPTEN)
        return()
    endif ()
    if (TARGET HuxerUI::Media)
        huxerui_use_library(${target} TARGET HuxerUI::Media)
    else ()
        huxerui_use_library(${target}
                TARGET HuxerUI::Media
                URL "https://github.com/HuxerUI/Lib-Media.git"
                COMMIT "331d4ca0931e06fbe393d073ac0443c199838a7e")
    endif ()
    if (NOT HUXERUI_LIBRARY_GRAPH_ONLY)
        target_compile_definitions(${target} PRIVATE AGENTKIT_PREVIEW_HAS_MEDIA=1)
    endif ()
endfunction()
