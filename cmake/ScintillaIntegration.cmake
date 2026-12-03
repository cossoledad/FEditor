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

# Keep Scintilla's selection gestures, but stop extending a UTF-8 word at a CJK boundary.
set(document_source_path "${scintilla_SOURCE_DIR}/src/Document.cxx")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${document_source_path}")
file(READ "${document_source_path}" document_source)
set(selection_start "Sci::Position Document::ExtendWordSelect(Sci::Position pos, int delta, bool onlyWordCharacters) const {")
string(FIND "${document_source}" "${selection_start}" selection_offset)
if(selection_offset EQUAL -1)
    message(FATAL_ERROR "Update the word selection hook for this Scintilla version.")
endif()
string(SUBSTRING "${document_source}" ${selection_offset} -1 selection_tail)
string(FIND "${selection_tail}" "\n\treturn MovePositionOutsideChar(pos, delta, true);\n}" selection_end)
if(selection_end EQUAL -1)
    message(FATAL_ERROR "Update the word selection hook for this Scintilla version.")
endif()
string(SUBSTRING "${selection_tail}" 0 ${selection_end} selection_original)
set(script_boundary [=[
	const Sci::Position anchor = pos;
	const auto isMark = [this](int character) {
		const auto category = charMap.CategoryFor(character);
		return category == ccMn || category == ccMc || category == ccMe;
	};
	const auto isMixedScriptBoundary = [&](Sci::Position boundary) {
		if (dbcsCodePage != CpUtf8 || boundary == anchor ||
		    boundary <= 0 || boundary >= LengthNoExcept())
			return false;
		const auto right = CharacterAfter(boundary);
		auto left = CharacterBefore(boundary);
		if (left.character < 0x80 && right.character < 0x80)
			return false;
		if (isMark(right.character))
			return false;
		// Combining marks belong to the preceding base character.
		while (isMark(left.character) && boundary > left.widthBytes) {
			boundary -= left.widthBytes;
			left = CharacterBefore(boundary);
		}
		return IsEastAsianWordCharacter(left.character) != IsEastAsianWordCharacter(right.character);
	};
]=])
string(REPLACE "${selection_start}" "${selection_start}\n${script_boundary}" selection_modified "${selection_original}")
set(selection_class_check "if (WordCharacterClass(ce.character) != ccStart)")
string(FIND "${selection_modified}" "${selection_class_check}" class_check_offset)
if(class_check_offset EQUAL -1)
    message(FATAL_ERROR "Update the word class checks for this Scintilla version.")
endif()
string(REPLACE "${selection_class_check}"
    "if (WordCharacterClass(ce.character) != ccStart ||\n\t\t\t    (ccStart == CharacterClass::word && isMixedScriptBoundary(pos)))"
    selection_modified "${selection_modified}")
string(REPLACE "${selection_original}" "${selection_modified}" document_source "${document_source}")
set(scintilla_document "${CMAKE_CURRENT_BINARY_DIR}/FEditorScintillaDocument.cxx")
file(CONFIGURE OUTPUT "${scintilla_document}" CONTENT "#include \"word_selection.h\"\n${document_source}" @ONLY)
