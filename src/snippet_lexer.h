#pragma once

#include <string>
#include <string_view>

namespace Scintilla { class ILexer5; }

std::string LexSnippet(Scintilla::ILexer5& lexer, std::string_view utf8);
