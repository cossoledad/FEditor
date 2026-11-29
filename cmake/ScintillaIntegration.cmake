# Apply the Chinese family to each DirectWrite
# layout so measuring and drawing use the same font without changing lexer styles.
set(scintilla_surface "${scintilla_SOURCE_DIR}/win32/SurfaceD2D.cxx")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${scintilla_surface}")
file(READ "${scintilla_surface}" scintilla_source)
set(layout_return "pTextFormat, maxWidth, maxHeight, layout.GetAddressOf());\n\tif (FAILED(hr)) {\n\t\treturn {};\n\t}\n\treturn layout;")
string(FIND "${scintilla_source}" "${layout_return}" layout_offset)
if(layout_offset EQUAL -1)
    message(FATAL_ERROR "Update the DirectWrite font hook for this Scintilla version.")
endif()
string(REPLACE "${layout_return}" "pTextFormat, maxWidth, maxHeight, layout.GetAddressOf());\n\tif (FAILED(hr)) {\n\t\treturn {};\n\t}\n\tApplyChineseEditorFace(layout.Get(), wsv);\n\treturn layout;" scintilla_source "${scintilla_source}")
set(scintilla_d2d "${CMAKE_CURRENT_BINARY_DIR}/FEditorSurfaceD2D.cxx")
file(CONFIGURE OUTPUT "${scintilla_d2d}" CONTENT "#include \"editor_fonts.h\"\n${scintilla_source}" @ONLY)

# The zero-size Scintilla control owns the source buffer of the large-file view.
# Its edit commands need caret offsets and undo, without measuring the source line.
set(editor_source_path "${scintilla_SOURCE_DIR}/src/Editor.cxx")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${editor_source_path}")
file(READ "${editor_source_path}" editor_source)
foreach(entry "void Editor::SetLastXChosen() {" "void Editor::EnsureCaretVisible(bool useMargin, bool vert, bool horiz) {")
    string(FIND "${editor_source}" "${entry}" entry_offset)
    if(entry_offset EQUAL -1)
        message(FATAL_ERROR "Update the zero-size editor hook for this Scintilla version.")
    endif()
    string(REPLACE "${entry}" "${entry}\n\tif (GetClientRectangle().Empty())\n\t\treturn;" editor_source "${editor_source}")
endforeach()
set(scintilla_editor "${CMAKE_CURRENT_BINARY_DIR}/FEditorScintillaEditor.cxx")
file(CONFIGURE OUTPUT "${scintilla_editor}" CONTENT "${editor_source}" @ONLY)
