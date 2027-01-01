cmake_minimum_required(VERSION 3.24)
project(FEditor VERSION 1.4.2 LANGUAGES C CXX RC)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Windows" OR NOT MSVC OR
   NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
    message(FATAL_ERROR "FEditor requires the MSVC Windows x64 toolchain.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_compile_options(/utf-8 /MP)
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN WINVER=0x0A00 _WIN32_WINNT=0x0A00)
set(CMAKE_VS_GLOBALS "UseMultiToolTask=true")

include(FetchContent)
set(FEDITOR_DEPENDENCY_ARCHIVES "" CACHE PATH "Directory with the official dependency ZIPs for offline builds")
if(FEDITOR_DEPENDENCY_ARCHIVES)
    set(dependency_url "${FEDITOR_DEPENDENCY_ARCHIVES}")
else()
    set(dependency_url "https://www.scintilla.org")
endif()
FetchContent_Declare(scintilla
    URL "${dependency_url}/scintilla569.zip"
    URL_HASH SHA256=FDDC637AFA6E3A9205A5AD67C777D711A921ED2797D792F3034010C1BE1539D6)
FetchContent_Declare(lexilla
    URL "${dependency_url}/lexilla555.zip"
    URL_HASH SHA256=713ADA097B7DA0594638E2C5723D8DEA486653C23EC2E0C12631DF7E5B7F0991)
set(md4c_version 0.6.0)
if(FEDITOR_DEPENDENCY_ARCHIVES)
    set(md4c_archive "${FEDITOR_DEPENDENCY_ARCHIVES}/md4c-${md4c_version}.zip")
    set(pcre2_archive "${FEDITOR_DEPENDENCY_ARCHIVES}/pcre2-10.49.zip")
else()
    set(md4c_archive "https://codeload.github.com/mity/md4c/zip/refs/tags/v${md4c_version}")
    set(pcre2_archive "https://github.com/PCRE2Project/pcre2/releases/download/pcre2-10.49/pcre2-10.49.zip")
endif()
set(PCRE2_BUILD_PCRE2GREP OFF)
set(PCRE2_BUILD_TESTS OFF)
# Fetch the source separately so the upstream install rules stay out of the portable ZIP.
FetchContent_Declare(pcre2
    URL "${pcre2_archive}"
    URL_HASH SHA256=40FA9173E167648FB872BEAAEAB667C8778EB37FABEEFFFA99A7753EDB1A9479
    SOURCE_SUBDIR feditor-fetch-only)
FetchContent_Declare(md4c
    URL "${md4c_archive}"
    URL_HASH SHA256=D7A4646572EB7D289AC2BC165307DD539EC33A394BF4A17B3860B3CC55B8F696
    SOURCE_SUBDIR feditor-fetch-only)
FetchContent_MakeAvailable(scintilla lexilla pcre2 md4c)
add_library(markdown_parser STATIC "${md4c_SOURCE_DIR}/src/md4c.c" "${md4c_SOURCE_DIR}/src/entity.c")
target_include_directories(markdown_parser PUBLIC "${md4c_SOURCE_DIR}/src")
add_subdirectory("${pcre2_SOURCE_DIR}" "${pcre2_BINARY_DIR}" EXCLUDE_FROM_ALL)

file(GLOB scintilla_core CONFIGURE_DEPENDS "${scintilla_SOURCE_DIR}/src/*.cxx")
list(REMOVE_ITEM scintilla_core "${scintilla_SOURCE_DIR}/src/Editor.cxx" "${scintilla_SOURCE_DIR}/src/Document.cxx")
set(scintilla_win32 HanjaDic ListBox PlatWin ScintillaWin SurfaceGDI)
list(TRANSFORM scintilla_win32 PREPEND "${scintilla_SOURCE_DIR}/win32/")
list(TRANSFORM scintilla_win32 APPEND ".cxx")
include(cmake/ScintillaIntegration.cmake)
add_library(scintilla_win STATIC ${scintilla_core} ${scintilla_win32} "${scintilla_d2d}" "${scintilla_editor}"
    "${scintilla_document}" src/editor_fonts.cpp src/snippet_lexer.cpp)
target_include_directories(scintilla_win PUBLIC "${scintilla_SOURCE_DIR}/include"
    PRIVATE "${scintilla_SOURCE_DIR}/src" "${scintilla_SOURCE_DIR}/win32" src)
target_link_libraries(scintilla_win PUBLIC gdi32 imm32 ole32 oleaut32 advapi32)

file(GLOB lexilla_support CONFIGURE_DEPENDS "${lexilla_SOURCE_DIR}/lexlib/*.cxx")
set(lexers LexCPP LexPython LexBash LexJSON LexHTML LexSQL LexVB LexPowerShell LexMarkdown LexProps LexTOML LexYAML LexRust LexCSS)
list(TRANSFORM lexers PREPEND "${lexilla_SOURCE_DIR}/lexers/")
list(TRANSFORM lexers APPEND ".cxx")
add_library(editor_lexers STATIC ${lexilla_support} ${lexers})
target_include_directories(editor_lexers PUBLIC "${lexilla_SOURCE_DIR}/include"
    PRIVATE "${lexilla_SOURCE_DIR}/lexlib" "${scintilla_SOURCE_DIR}/include")

add_library(editor_localization STATIC src/localization.cpp)
# Only link the SDK loader. The runtime and diagram libraries are not bundled.
set(webview_sdk "1.0.3650.58")
set(webview_url "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/${webview_sdk}/microsoft.web.webview2.${webview_sdk}.nupkg")
if(FEDITOR_DEPENDENCY_ARCHIVES)
    set(webview_url "${FEDITOR_DEPENDENCY_ARCHIVES}/webview2-${webview_sdk}.zip")
endif()
FetchContent_Declare(webview_sdk_files URL "${webview_url}"
    DOWNLOAD_NAME "webview2.zip"
    URL_HASH SHA256=911A472128C82AC8BAA0C486C23342CC9DD6E7DC50D754E676726642CA065C60)
FetchContent_MakeAvailable(webview_sdk_files)
set(webview_native "${webview_sdk_files_SOURCE_DIR}/build/native")
install(FILES "${webview_sdk_files_SOURCE_DIR}/LICENSE.txt" DESTINATION licenses RENAME WebView2.txt)
install(FILES "${webview_sdk_files_SOURCE_DIR}/NOTICE.txt" DESTINATION licenses RENAME WebView2-NOTICE.txt)

set(formatter_sources src/formatter_tools.cpp src/document_format.cpp src/xml_format.cpp src/layout_format.cpp
    src/config_format.cpp src/web_format.cpp src/sql_format.cpp)
add_library(editor_core STATIC src/icon_manager.cpp src/editor.cpp src/text_link.cpp src/item_picker.cpp src/file_search.cpp src/file_search_window.cpp
    src/diagram_components.cpp src/diagram_engine.cpp src/diagram_host.cpp src/tool_download.cpp src/tool_catalog.cpp
    src/markdown_render.cpp src/markdown_preview.cpp src/markdown_pdf.cpp src/pdf_layout.cpp src/pdf_html.cpp src/markdown_image.cpp src/markdown_fences.cpp
     src/file_compare.cpp src/compare_window.cpp src/replacement_plan.cpp src/log_analysis.cpp src/file_monitor.cpp src/line_edit.cpp src/match_list.cpp src/editor_settings.cpp src/font_dialog.cpp src/owned_window_chrome.cpp
    src/document_file.cpp src/file_version.cpp src/text_io.cpp src/binary_view.cpp src/session_store.cpp
    src/language_detection.cpp src/syntax.cpp ${formatter_sources} src/search_pattern.cpp src/multiline_regex.cpp src/search_matches.cpp
    src/portable.cpp src/print_document.cpp src/system_print.cpp src/shell_integration.cpp src/text_viewport.cpp)
target_include_directories(editor_core PRIVATE "${lexilla_SOURCE_DIR}/lexlib" assets)
target_compile_options(editor_core PRIVATE /W4)
target_include_directories(editor_core SYSTEM PRIVATE "${webview_native}/include")
target_link_libraries(editor_core PUBLIC "${webview_native}/x64/WebView2LoaderStatic.lib" bcrypt version)
add_executable(FEditor WIN32 src/workspace.cpp src/portable_update.cpp src/component_manager.cpp src/component_dialog.cpp
    src/editor.rc src/editor.manifest assets/feditor.ico)
set_source_files_properties(src/editor.rc PROPERTIES OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/feditor.ico;${CMAKE_CURRENT_SOURCE_DIR}/src/portable_update.ps1")
target_include_directories(FEditor PRIVATE "${lexilla_SOURCE_DIR}/lexlib" assets)
target_compile_options(FEditor PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W4>)
target_compile_definitions(FEditor PRIVATE FEDITOR_VERSION="${PROJECT_VERSION}"
    FEDITOR_VERSION_MAJOR=${PROJECT_VERSION_MAJOR} FEDITOR_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    FEDITOR_VERSION_PATCH=${PROJECT_VERSION_PATCH})
target_link_libraries(FEditor PRIVATE editor_core bcrypt delayimp)
target_link_options(FEditor PRIVATE /DELAYLOAD:winspool.drv)
target_link_libraries(editor_core PUBLIC msimg32 winspool markdown_parser scintilla_win editor_lexers editor_localization pcre2-8-static
    comdlg32 comctl32 shell32 xmllite shlwapi uxtheme d2d1 d3d11 dwrite windowscodecs runtimeobject crypt32)
include(cmake/BundleClangFormat.cmake)
set_source_files_properties(src/component_manager.cpp PROPERTIES COMPILE_DEFINITIONS
    "MD4C_VERSION=\"${md4c_version}\";CLANG_FORMAT_VERSION=\"${clang_format_version}\"")

include(CTest)
if(BUILD_TESTING)
    add_executable(file_search_test tests/file_search_test.cpp src/editor.rc src/editor.manifest)
    target_include_directories(file_search_test PRIVATE src assets)
    target_compile_definitions(file_search_test PRIVATE $<TARGET_PROPERTY:FEditor,COMPILE_DEFINITIONS>)
    target_link_libraries(file_search_test PRIVATE editor_core)
    target_compile_options(file_search_test PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W4>)
    add_test(NAME file_search_and_navigation COMMAND file_search_test)
    set_tests_properties(file_search_and_navigation PROPERTIES TIMEOUT 40)

    add_executable(workflow_test tests/workflow_test.cpp src/editor.rc src/editor.manifest)
    target_include_directories(workflow_test PRIVATE src assets)
    target_compile_definitions(workflow_test PRIVATE $<TARGET_PROPERTY:FEditor,COMPILE_DEFINITIONS>)
    target_link_libraries(workflow_test PRIVATE editor_core)
    target_compile_options(workflow_test PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W4>)
    add_test(NAME editor_workflows COMMAND workflow_test)
    set_tests_properties(editor_workflows PROPERTIES TIMEOUT 30)

    add_executable(live_detection_test tests/live_detection_test.cpp src/editor.manifest)
    target_include_directories(live_detection_test PRIVATE src)
    target_link_libraries(live_detection_test PRIVATE editor_core)
    target_compile_options(live_detection_test PRIVATE /W4)
    add_test(NAME live_language_detection COMMAND live_detection_test)
    set_tests_properties(live_language_detection PROPERTIES TIMEOUT 20)
    add_executable(link_test tests/link_test.cpp)
    target_include_directories(link_test PRIVATE src)
    target_link_libraries(link_test PRIVATE editor_core)
    target_compile_options(link_test PRIVATE /W4)
    add_test(NAME link_navigation COMMAND link_test)

    add_executable(diagram_test tests/diagram_test.cpp src/component_manager.cpp)
    target_include_directories(diagram_test PRIVATE src)
    target_link_libraries(diagram_test PRIVATE editor_core)
    add_test(NAME markdown_diagrams COMMAND diagram_test)

    add_executable(markdown_pdf_test tests/markdown_pdf_test.cpp src/editor.manifest)
    target_include_directories(markdown_pdf_test PRIVATE src)
    target_link_libraries(markdown_pdf_test PRIVATE editor_core)
    target_compile_options(markdown_pdf_test PRIVATE /W4)
    add_test(NAME markdown_pdf COMMAND markdown_pdf_test)
    set_tests_properties(markdown_pdf PROPERTIES TIMEOUT 180)

    add_executable(markdown_test tests/markdown_test.cpp src/editor.manifest)
    target_include_directories(markdown_test PRIVATE src)
    target_link_libraries(markdown_test PRIVATE editor_core)
    target_compile_options(markdown_test PRIVATE /W4)
    add_test(NAME markdown_live_preview COMMAND markdown_test)
    set_tests_properties(markdown_live_preview PROPERTIES TIMEOUT 35)

    add_executable(compare_test tests/compare_test.cpp)
    target_include_directories(compare_test PRIVATE src)
    target_link_libraries(compare_test PRIVATE editor_core)
    target_compile_options(compare_test PRIVATE /W4)
    add_test(NAME compare_alignment COMMAND compare_test)
    add_test(NAME compare_command_line COMMAND "${CMAKE_COMMAND}" "-DAPP=$<TARGET_FILE:FEditor>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/compare_cli.cmake")

    add_executable(large_edit_test tests/large_edit_test.cpp src/editor.manifest)
    target_include_directories(large_edit_test PRIVATE src)
    target_link_libraries(large_edit_test PRIVATE editor_core)
    target_compile_options(large_edit_test PRIVATE /W4)
    add_test(NAME large_document_editing COMMAND large_edit_test)
    set_tests_properties(large_document_editing PROPERTIES TIMEOUT 45)

    add_executable(log_analysis_test tests/log_analysis_test.cpp src/log_analysis.cpp src/multiline_regex.cpp)
    target_include_directories(log_analysis_test PRIVATE src)
    target_link_libraries(log_analysis_test PRIVATE pcre2-8-static)
    target_compile_options(log_analysis_test PRIVATE /W4)
    add_test(NAME log_filter_context_and_export COMMAND log_analysis_test)

    add_executable(line_edit_test tests/line_edit_test.cpp src/line_edit.cpp)
    target_include_directories(line_edit_test PRIVATE src)
    target_compile_options(line_edit_test PRIVATE /W4)
    target_link_libraries(line_edit_test PRIVATE scintilla_win)
    add_test(NAME line_operations_and_bookmarks COMMAND line_edit_test)

    add_executable(print_layout_test tests/print_layout_test.cpp)
    target_include_directories(print_layout_test PRIVATE src)
    target_compile_options(print_layout_test PRIVATE /W4)
    add_test(NAME print_layout COMMAND print_layout_test)

    add_executable(text_io_test tests/text_io_test.cpp src/file_monitor.cpp src/text_io.cpp src/file_version.cpp src/document_file.cpp
        src/binary_view.cpp src/session_store.cpp src/editor_settings.cpp src/shell_integration.cpp src/text_viewport.cpp)
    target_include_directories(text_io_test PRIVATE src)
    target_compile_options(text_io_test PRIVATE /W4)
    target_link_libraries(text_io_test PRIVATE scintilla_win editor_localization shell32)
    add_test(NAME log_follow_and_rotation COMMAND text_io_test --log-follow)
    add_test(NAME text_io_round_trip COMMAND text_io_test)
    add_test(NAME document_file_conflicts COMMAND text_io_test --document-conflicts)
    add_test(NAME encoding_conversion COMMAND text_io_test --encoding-conversion)
    add_test(NAME binary_search_navigation COMMAND text_io_test --binary-navigation)
    add_test(NAME streamed_draft_recovery COMMAND text_io_test --large-recovery)
    set_tests_properties(streamed_draft_recovery PROPERTIES TIMEOUT 30)
    add_test(NAME workspace_session_recovery COMMAND text_io_test --session-recovery)
    add_test(NAME portable_preferences_and_shell_integration COMMAND text_io_test --portable-preferences)
    add_test(NAME large_text_viewport COMMAND text_io_test --large-viewport)
    add_test(NAME mixed_script_word_selection COMMAND text_io_test --word-selection)

    add_executable(search_editing_test tests/search_editing_test.cpp src/search_pattern.cpp src/multiline_regex.cpp src/search_matches.cpp)
    target_include_directories(search_editing_test PRIVATE src)
    target_compile_options(search_editing_test PRIVATE /W4)
    target_link_libraries(search_editing_test PRIVATE pcre2-8-static)
    add_test(NAME search_patterns_and_undo_grouping COMMAND search_editing_test)

    add_executable(syntax_test tests/syntax_test.cpp src/syntax.cpp src/icon_manager.cpp)
    target_include_directories(syntax_test PRIVATE src "${lexilla_SOURCE_DIR}/lexlib")
    target_compile_options(syntax_test PRIVATE /W4)
    target_link_libraries(syntax_test PRIVATE msimg32 scintilla_win editor_lexers editor_localization d2d1 dwrite)
    add_test(NAME syntax_highlighting COMMAND syntax_test)

    add_executable(formatter_tools_test tests/formatter_tools_test.cpp src/component_manager.cpp)
    target_include_directories(formatter_tools_test PRIVATE src)
    target_compile_options(formatter_tools_test PRIVATE /W4)
    target_link_libraries(formatter_tools_test PRIVATE editor_core bcrypt)
    add_test(NAME portable_formatting_tools COMMAND formatter_tools_test)

    add_executable(layout_format_test tests/layout_format_test.cpp)
    target_include_directories(layout_format_test PRIVATE src)
    target_compile_options(layout_format_test PRIVATE /W4)
    target_link_libraries(layout_format_test PRIVATE editor_core)
    add_test(NAME builtin_formatters COMMAND layout_format_test)

    add_executable(document_format_test tests/document_format_test.cpp src/portable.cpp ${formatter_sources} src/language_detection.cpp)
    target_include_directories(document_format_test PRIVATE src)
    target_compile_options(document_format_test PRIVATE /W4)
    target_link_libraries(document_format_test PRIVATE editor_localization ole32 xmllite shlwapi)
    add_test(NAME document_format COMMAND document_format_test --bundled-clang)
    find_program(GOFMT_TOOL gofmt)
    find_program(RUSTFMT_TOOL rustfmt)
    if(GOFMT_TOOL)
        add_test(NAME format_go COMMAND document_format_test --go)
    endif()
    if(RUSTFMT_TOOL)
        add_test(NAME format_rust COMMAND document_format_test --rust)
    endif()
    add_test(NAME bundled_clang_format COMMAND "$<TARGET_FILE_DIR:FEditor>/clang-format.exe" --version)
    set_tests_properties(bundled_clang_format PROPERTIES PASS_REGULAR_EXPRESSION "clang-format version 23[.]1[.]5")
endif()

install(TARGETS FEditor RUNTIME DESTINATION .)
install(FILES licenses/FolioResearch.txt DESTINATION licenses)
install(FILES "${md4c_SOURCE_DIR}/LICENSE.md" DESTINATION licenses RENAME MD4C.txt)
install(FILES "${scintilla_SOURCE_DIR}/License.txt" DESTINATION licenses RENAME Scintilla.txt)
install(FILES "${lexilla_SOURCE_DIR}/License.txt" DESTINATION licenses RENAME Lexilla.txt)
install(FILES "${pcre2_SOURCE_DIR}/LICENCE.md" DESTINATION licenses RENAME PCRE2.txt)

set(CPACK_GENERATOR ZIP)
set(CPACK_PACKAGE_FILE_NAME "${PROJECT_NAME}-${PROJECT_VERSION}-win-x64")
include(CPack)
