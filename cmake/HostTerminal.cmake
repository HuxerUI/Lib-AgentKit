function(agentkit_host_link_terminal target)
    if (POLICY CMP0168)
        set(CMAKE_POLICY_DEFAULT_CMP0168 NEW)
    endif ()
    if (TARGET HuxerUI::Terminal)
        huxerui_use_library(${target} TARGET HuxerUI::Terminal)
    else ()
        huxerui_use_library(${target}
                TARGET HuxerUI::Terminal
                URL "https://github.com/HuxerUI/Lib-Terminal.git"
                COMMIT "524ed27db3a3750662f98231e08436ae595f5015")
    endif ()
endfunction()
