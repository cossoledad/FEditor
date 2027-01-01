set(clang_format_hash 18a4a1a698dd52ed4e288c97d99e93910f8f9d0128b266f65021ecf39c85d034)
set(clang_format_version 23.1.5)
set(clang_format_wheel clang_format-${clang_format_version}-py2.py3-none-win_amd64.whl)
if(FEDITOR_DEPENDENCY_ARCHIVES)
    set(clang_format_archive "${FEDITOR_DEPENDENCY_ARCHIVES}/${clang_format_wheel}")
else()
    set(clang_format_archive "${CMAKE_CURRENT_BINARY_DIR}/dependencies/${clang_format_wheel}")
    if(EXISTS "${clang_format_archive}")
        file(SHA256 "${clang_format_archive}" clang_format_actual_hash)
    endif()
    if(NOT clang_format_actual_hash STREQUAL clang_format_hash)
        file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/dependencies")
        file(DOWNLOAD
            "https://files.pythonhosted.org/packages/7b/67/b91fb3483ca5cdb468fa5e72d836736de5ec29154cc3f58718de6192bc12/${clang_format_wheel}"
            "${clang_format_archive}.download"
            TLS_VERIFY ON EXPECTED_HASH "SHA256=${clang_format_hash}")
        file(RENAME "${clang_format_archive}.download" "${clang_format_archive}")
    endif()
endif()
file(SHA256 "${clang_format_archive}" clang_format_actual_hash)
if(NOT clang_format_actual_hash STREQUAL clang_format_hash)
    message(FATAL_ERROR "clang-format wheel checksum mismatch: ${clang_format_archive}")
endif()
set(clang_format_dir "${CMAKE_CURRENT_BINARY_DIR}/dependencies/clang-format-${clang_format_version}")
set(clang_format_exe "${clang_format_dir}/clang_format/data/bin/clang-format.exe")
if(NOT EXISTS "${clang_format_exe}")
    file(ARCHIVE_EXTRACT INPUT "${clang_format_archive}" DESTINATION "${clang_format_dir}")
endif()

set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
include(InstallRequiredSystemLibraries)
set(clang_format_runtime ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS})
list(FILTER clang_format_runtime INCLUDE REGEX "/(msvcp140|vcruntime140|vcruntime140_1)\\.dll$")
list(LENGTH clang_format_runtime clang_format_runtime_count)
if(NOT clang_format_runtime_count EQUAL 3)
    message(FATAL_ERROR "MSVC's x64 redistributable CRT files are required to package clang-format.")
endif()

install(PROGRAMS "${clang_format_exe}" ${clang_format_runtime} DESTINATION .)
set(clang_format_licenses "${clang_format_dir}/clang_format-${clang_format_version}.dist-info/licenses")
install(FILES "${clang_format_licenses}/LICENSE.md" DESTINATION licenses RENAME LLVM.txt)
install(FILES "${clang_format_licenses}/COPYING.md" DESTINATION licenses RENAME ClangFormatDistribution.txt)

add_custom_command(TARGET FEditor POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${clang_format_exe}" ${clang_format_runtime}
            "$<TARGET_FILE_DIR:FEditor>"
    VERBATIM)
