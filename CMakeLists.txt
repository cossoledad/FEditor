cmake_minimum_required(VERSION 3.24)
project(FEditor VERSION 0.6.0 LANGUAGES C CXX RC)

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
if(FEDITOR_DEPENDENCY_ARCHIVES)
    set(pcre2_archive "${FEDITOR_DEPENDENCY_ARCHIVES}/pcre2-10.49.zip")
else()
    set(pcre2_archive "https://github.com/PCRE2Project/pcre2/releases/download/pcre2-10.49/pcre2-10.49.zip")
endif()
set(PCRE2_BUILD_PCRE2GREP OFF)
set(PCRE2_BUILD_TESTS OFF)
# Fetch the source separately so the upstream install rules stay out of the portable ZIP.
FetchContent_Declare(pcre2
    URL "${pcre2_archive}"
    URL_HASH SHA256=40FA9173E167648FB872BEAAEAB667C8778EB37FABEEFFFA99A7753EDB1A9479
    SOURCE_SUBDIR feditor-fetch-only)
FetchContent_MakeAvailable(scintilla lexilla pcre2)
add_subdirectory("${pcre2_SOURCE_DIR}" "${pcre2_BINARY_DIR}" EXCLUDE_FROM_ALL)

file(GLOB scintilla_core CONFIGURE_DEPENDS "${scintilla_SOURCE_DIR}/src/*.cxx")
set(scintilla_win32 HanjaDic ListBox PlatWin ScintillaWin SurfaceD2D SurfaceGDI)
list(TRANSFORM scintilla_win32 PREPEND "${scintilla_SOURCE_DIR}/win32/")
list(TRANSFORM scintilla_win32 APPEND ".cxx")
add_library(scintilla_win STATIC ${scintilla_core} ${scintilla_win32})
target_include_directories(scintilla_win PUBLIC "${scintilla_SOURCE_DIR}/include"
    PRIVATE "${scintilla_SOURCE_DIR}/src")
target_link_libraries(scintilla_win PUBLIC gdi32 imm32 ole32 oleaut32 advapi32)

file(GLOB lexilla_support CONFIGURE_DEPENDS "${lexilla_SOURCE_DIR}/lexlib/*.cxx")
set(lexers LexCPP LexPython LexBash LexJSON LexHTML)
list(TRANSFORM lexers PREPEND "${lexilla_SOURCE_DIR}/lexers/")
list(TRANSFORM lexers APPEND ".cxx")
add_library(editor_lexers STATIC ${lexilla_support} ${lexers})
target_include_directories(editor_lexers PUBLIC "${lexilla_SOURCE_DIR}/include"
    PRIVATE "${lexilla_SOURCE_DIR}/lexlib" "${scintilla_SOURCE_DIR}/include")

add_library(editor_localization STATIC src/localization.cpp)
set(FEDITOR_MSIX_PUBLISHER "CN=FEditor" CACHE STRING "Subject of the Windows 11 context menu signing certificate")
set(FEDITOR_MSIX_SIGNER "" CACHE STRING "Optional SHA-1 thumbprint of a trusted MSIX signing certificate")
set(FEDITOR_MSIX_PUBLISHER_XML "${FEDITOR_MSIX_PUBLISHER}")
string(REPLACE "&" "&amp;" FEDITOR_MSIX_PUBLISHER_XML "${FEDITOR_MSIX_PUBLISHER_XML}")
string(REPLACE "\"" "&quot;" FEDITOR_MSIX_PUBLISHER_XML "${FEDITOR_MSIX_PUBLISHER_XML}")
string(REPLACE "<" "&lt;" FEDITOR_MSIX_PUBLISHER_XML "${FEDITOR_MSIX_PUBLISHER_XML}")
configure_file(src/editor.manifest "${CMAKE_CURRENT_BINARY_DIR}/editor.manifest" @ONLY)
add_executable(FEditor WIN32 src/workspace.cpp src/editor.cpp src/editor_settings.cpp
    src/document_file.cpp src/file_version.cpp src/text_io.cpp src/binary_view.cpp src/session_store.cpp
    src/language_detection.cpp src/syntax.cpp src/document_format.cpp src/search_pattern.cpp src/multiline_regex.cpp
    src/portable.cpp src/print_document.cpp src/shell_integration.cpp src/modern_explorer.cpp
    src/editor.rc "${CMAKE_CURRENT_BINARY_DIR}/editor.manifest" assets/feditor.ico)
set_source_files_properties(src/editor.rc PROPERTIES OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/feditor.ico")
target_include_directories(FEditor PRIVATE "${lexilla_SOURCE_DIR}/lexlib" assets)
target_compile_options(FEditor PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W4>)
target_compile_definitions(FEditor PRIVATE FEDITOR_VERSION="${PROJECT_VERSION}"
    FEDITOR_MSIX_PUBLISHER=L"${FEDITOR_MSIX_PUBLISHER}"
    FEDITOR_VERSION_MAJOR=${PROJECT_VERSION_MAJOR} FEDITOR_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    FEDITOR_VERSION_PATCH=${PROJECT_VERSION_PATCH})
target_link_libraries(FEditor PRIVATE scintilla_win editor_lexers editor_localization pcre2-8-static
    comdlg32 comctl32 shell32 shlwapi uxtheme windowsapp wintrust)
include(cmake/ExplorerPackage.cmake)
include(cmake/BundleClangFormat.cmake)

include(CTest)
if(BUILD_TESTING)
    add_executable(text_io_test tests/text_io_test.cpp src/text_io.cpp src/file_version.cpp src/document_file.cpp
        src/binary_view.cpp src/session_store.cpp src/editor_settings.cpp src/shell_integration.cpp)
    target_include_directories(text_io_test PRIVATE src)
    target_compile_options(text_io_test PRIVATE /W4)
    target_link_libraries(text_io_test PRIVATE scintilla_win editor_localization shell32)
    add_test(NAME text_io_round_trip COMMAND text_io_test)
    add_test(NAME document_file_conflicts COMMAND text_io_test --document-conflicts)
    add_test(NAME encoding_conversion COMMAND text_io_test --encoding-conversion)
    add_test(NAME binary_search_navigation COMMAND text_io_test --binary-navigation)
    add_test(NAME workspace_session_recovery COMMAND text_io_test --session-recovery)
    add_test(NAME portable_preferences_and_shell_integration COMMAND text_io_test --portable-preferences)

    add_executable(explorer_command_test tests/explorer_command_test.cpp)
    target_link_libraries(explorer_command_test PRIVATE ole32)
    add_test(NAME explorer_command_com_activation COMMAND explorer_command_test "$<TARGET_FILE:FEditorShell>")

    add_executable(search_editing_test tests/search_editing_test.cpp src/search_pattern.cpp src/multiline_regex.cpp)
    target_include_directories(search_editing_test PRIVATE src)
    target_compile_options(search_editing_test PRIVATE /W4)
    target_link_libraries(search_editing_test PRIVATE pcre2-8-static)
    add_test(NAME search_patterns_and_undo_grouping COMMAND search_editing_test)

    add_executable(document_format_test tests/document_format_test.cpp src/document_format.cpp src/language_detection.cpp)
    target_include_directories(document_format_test PRIVATE src)
    target_compile_options(document_format_test PRIVATE /W4)
    target_link_libraries(document_format_test PRIVATE editor_localization ole32)
    add_test(NAME document_format COMMAND document_format_test --bundled-clang)
    add_test(NAME bundled_clang_format COMMAND "$<TARGET_FILE_DIR:FEditor>/clang-format.exe" --version)
    set_tests_properties(bundled_clang_format PROPERTIES PASS_REGULAR_EXPRESSION "clang-format version 23[.]1[.]5")
endif()

install(TARGETS FEditor RUNTIME DESTINATION .)
install(FILES "${scintilla_SOURCE_DIR}/License.txt" DESTINATION licenses RENAME Scintilla.txt)
install(FILES "${lexilla_SOURCE_DIR}/License.txt" DESTINATION licenses RENAME Lexilla.txt)
install(FILES "${pcre2_SOURCE_DIR}/LICENCE.md" DESTINATION licenses RENAME PCRE2.txt)

set(CPACK_GENERATOR ZIP)
set(CPACK_PACKAGE_FILE_NAME "${PROJECT_NAME}-${PROJECT_VERSION}-win-x64")
include(CPack)
