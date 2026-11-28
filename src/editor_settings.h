#pragma once

struct EditorSettings {
    bool wrap = true;
    bool lineNumbers = true;
    bool showEol = true;
    bool showWhitespace = true;
    bool tabsAtBottom = false;
};

EditorSettings ReadEditorSettings();
void SaveEditorSettings(const EditorSettings& settings);
