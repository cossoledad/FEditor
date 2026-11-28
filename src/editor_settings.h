#pragma once

struct EditorSettings {
    bool wrap = false;
    bool lineNumbers = true;
    bool showEol = true;
    bool showWhitespace = true;
    bool tabsAtBottom = false;
    bool hideSingleTab = false;
};

EditorSettings ReadEditorSettings();
void SaveEditorSettings(const EditorSettings& settings);
