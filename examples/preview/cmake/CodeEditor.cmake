function(agentkit_preview_link_code_editor target)
    get_filename_component(editor_sibling
            "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../../../../Lib-CodeEditor" ABSOLUTE)
    if (EXISTS "${editor_sibling}/CMakeLists.txt")
        huxerui_use_library(${target} TARGET HuxerUI::CodeEditor PATH "${editor_sibling}")
    else ()
        huxerui_use_library(${target}
                TARGET HuxerUI::CodeEditor
                URL "https://github.com/HuxerUI/Lib-CodeEditor.git"
                COMMIT "4139116e3ffff322ca32f5e9d9d017f83c0db9bd")
    endif ()
    if (WIN32 AND NOT HUXERUI_LIBRARY_GRAPH_ONLY)
        target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    endif ()
endfunction()
