add_library(FEditorShell SHARED src/explorer_command.cpp src/explorer_command.rc src/explorer_command.def)
target_include_directories(FEditorShell PRIVATE assets)
target_compile_options(FEditorShell PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W4>)
target_link_libraries(FEditorShell PRIVATE shlwapi ole32 runtimeobject)
set_source_files_properties(src/explorer_command.rc PROPERTIES
    OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/feditor.ico")
install(TARGETS FEditorShell RUNTIME DESTINATION .)
install(FILES assets/feditor.png DESTINATION .)

set(sdk_bin "$ENV{ProgramFiles\(x86\)}/Windows Kits/10/bin/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64")
find_program(FEDITOR_MAKEAPPX NAMES makeappx HINTS "${sdk_bin}")
if(FEDITOR_MAKEAPPX)
    set(package_dir "${CMAKE_CURRENT_BINARY_DIR}/explorer-package")
    set(unsigned_package "${CMAKE_CURRENT_BINARY_DIR}/FEditor.ContextMenu.unsigned.msix")
    configure_file(src/explorer_package.xml.in "${package_dir}/AppxManifest.xml" @ONLY)
    add_custom_command(OUTPUT "${unsigned_package}"
        COMMAND "${FEDITOR_MAKEAPPX}" pack /o /nv /d "${package_dir}" /p "${unsigned_package}"
        DEPENDS "${package_dir}/AppxManifest.xml" VERBATIM)
    add_custom_target(explorer_package DEPENDS "${unsigned_package}")
endif()

if(FEDITOR_MSIX_SIGNER)
    if(NOT FEDITOR_MAKEAPPX)
        message(FATAL_ERROR "MakeAppx is required to build the signed context menu package.")
    endif()
    find_program(FEDITOR_SIGNTOOL NAMES signtool HINTS "${sdk_bin}" REQUIRED)
    set(signed_package "${CMAKE_CURRENT_BINARY_DIR}/FEditor.ContextMenu.msix")
    set(signing_package "${CMAKE_CURRENT_BINARY_DIR}/FEditor.ContextMenu.signing.msix")
    add_custom_command(OUTPUT "${signed_package}"
        COMMAND "${CMAKE_COMMAND}" -E copy "${unsigned_package}" "${signing_package}"
        COMMAND "${FEDITOR_SIGNTOOL}" sign /fd SHA256 /sha1 "${FEDITOR_MSIX_SIGNER}" "${signing_package}"
        COMMAND "${CMAKE_COMMAND}" -E rename "${signing_package}" "${signed_package}"
        DEPENDS "${unsigned_package}" VERBATIM)
    add_custom_target(explorer_package_signed ALL DEPENDS "${signed_package}")
    add_dependencies(FEditor explorer_package_signed)
    add_custom_command(TARGET FEditor POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${signed_package}" "$<TARGET_FILE_DIR:FEditor>")
    install(FILES "${signed_package}" DESTINATION .)
endif()
