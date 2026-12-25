#include "snippet_lexer.h"

// Use the same Scintilla document implementation as the editor, without
// creating a window or accessing a live document on the preview worker.
#include <cassert>
#include <climits>
#include <cstring>
#include <algorithm>
#include <array>
#include <chrono>
#include <forward_list>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <vector>

#include "ScintillaTypes.h"
#include "ILoader.h"
#include "ILexer.h"
#include "Debugging.h"
#include "CharacterType.h"
#include "CharacterCategoryMap.h"
#include "Position.h"
#include "SplitVector.h"
#include "Partitioning.h"
#include "RunStyles.h"
#include "CellBuffer.h"
#include "PerLine.h"
#include "CharClassify.h"
#include "Decoration.h"
#include "CaseFolder.h"
#include "Document.h"

std::string LexSnippet(Scintilla::ILexer5& lexer, std::string_view utf8) {
    Scintilla::Internal::Document document(Scintilla::DocumentOption::Default);
    document.SetUndoCollection(false);
    document.SetDBCSCodePage(65001);
    document.InsertString(0, utf8);
    lexer.Lex(0, document.Length(), 0, &document);
    std::string styles(utf8.size(), 0);
    for (std::size_t i = 0; i < styles.size(); ++i)
        styles[i] = document.StyleAt(i);
    return styles;
}
