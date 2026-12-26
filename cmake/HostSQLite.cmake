function(agentkit_host_use_sqlite_session_store target)
    if (NOT HUXERUI_LIBRARY_GRAPH_ONLY)
        target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../support")
        target_sources(${target} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../support/sqlite_session_store.cpp")
    endif ()

    if (TARGET HuxerUI::SQLite)
        huxerui_use_library(${target} TARGET HuxerUI::SQLite)
    else ()
        huxerui_use_library(${target}
                TARGET HuxerUI::SQLite
                URL "https://github.com/HuxerUI/Lib-SQLite.git"
                COMMIT "2f3da2f6ac095912110326cdd5794a5f392b705a"
        )
    endif ()
endfunction()
