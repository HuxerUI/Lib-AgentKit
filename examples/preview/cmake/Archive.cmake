function(agentkit_preview_link_archive target)
    if (POLICY CMP0168)
        set(CMAKE_POLICY_DEFAULT_CMP0168 NEW)
    endif ()
    if (TARGET HuxerUI::Archive)
        huxerui_use_library(${target} TARGET HuxerUI::Archive)
    else ()
        huxerui_use_library(${target}
                TARGET HuxerUI::Archive
                URL "https://github.com/HuxerUI/Lib-Archive.git"
                COMMIT "4029f14a25294cc371d315767297dea4e65cd416"
        )
    endif ()
endfunction()
