#pragma once

#include <string_view>

struct IDWriteTextLayout;
void SetChineseEditorFace(std::wstring_view face);
void ApplyChineseEditorFace(IDWriteTextLayout* layout, std::wstring_view text) noexcept;
bool IsCjkEditorCharacter(unsigned cp) noexcept;
