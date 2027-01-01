#include <algorithm>
#include <exception>
#include <fstream>
#include <functional>
#include <iostream>
#include <stdexcept>

#include <objbase.h>

#include "ILoader.h"
#include "Scintilla.h"
#include "binary_view.h"
#include "background_writer.h"
#include "document_file.h"
#include "file_monitor.h"
#include "editor_settings.h"
#include "localization.h"
#include "session_store.h"
#include "shell_integration.h"
#include "text_io.h"
#include "utf8_unit.h"

namespace {
class CaptureLoader final : public Scintilla::ILoader {
public:
    explicit CaptureLoader(std::string& output, std::function<void()> onData = {})
        : output_(output), onData_(std::move(onData)) {}

    int SCI_METHOD Release() override {
        delete this;
        return 0;
    }
    int SCI_METHOD AddData(const char* bytes, Sci_Position length) override {
        output_.append(bytes, static_cast<std::size_t>(length));
        if (auto callback = std::exchange(onData_, {}))
            callback();
        return SC_STATUS_OK;
    }
    void* SCI_METHOD ConvertToDocument() override { return nullptr; }

private:
    std::string& output_;
    std::function<void()> onData_;
};

void Check(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void TestMixedScriptWordSelection() {
    const auto instance = GetModuleHandleW(nullptr);
    Check(Scintilla_RegisterClasses(instance) != FALSE, "Could not register the test control.");
    const auto editor = CreateWindowW(L"Scintilla", L"", WS_POPUP, 0, 0, 480, 100,
                                      nullptr, nullptr, instance, nullptr);
    Check(editor != nullptr, "Could not create the test control.");
    SendMessageW(editor, SCI_SETCODEPAGE, SC_CP_UTF8, 0);
    const auto expect = [&](const char* text, const char* word, std::size_t clickOffset = 0) {
        SendMessageW(editor, SCI_SETTEXT, 0, reinterpret_cast<LPARAM>(text));
        const std::string_view document(text);
        const std::string_view selection(word);
        const auto expected = document.find(selection);
        Check(expected != std::string_view::npos, "Missing selection fixture.");
        const auto click = expected + clickOffset;
        const auto after = SendMessageW(editor, SCI_POSITIONAFTER, click, 0);
        const auto start = SendMessageW(editor, SCI_WORDSTARTPOSITION, after, 0);
        const auto end = SendMessageW(editor, SCI_WORDENDPOSITION, click, 0);
        Check(start == static_cast<LRESULT>(expected) && end == static_cast<LRESULT>(expected + selection.size()),
              text);
    };
    expect("一种新的idea", "idea", 1);
    expect("一种新的idea", "一种新的", 3);
    expect("变量foo_bar42末尾", "foo_bar42", 3);
    expect("Café词语", "Café", 3);
    expect("Cafe\u0301词语", "Cafe\u0301", 4);
    expect("𠮷野󠄀idea", "𠮷野󠄀", 7);
    expect("𠮷野󠄀idea", "idea");
    expect("ＡＢＣかな한국", "ＡＢＣ", 3);
    expect("ＡＢＣかな한국", "かな한국", 3);
    expect("hello, world", ",");
    expect("hello, world", " ");

    SendMessageW(editor, SCI_SETTEXT, 0, reinterpret_cast<LPARAM>("一种新的idea"));
    const auto x = SendMessageW(editor, SCI_POINTXFROMPOSITION, 0, 13) + 1;
    const auto y = SendMessageW(editor, SCI_POINTYFROMPOSITION, 0, 13) + 2;
    const auto point = MAKELPARAM(x, y);
    for (int click = 0; click < 2; ++click) {
        SendMessageW(editor, WM_LBUTTONDOWN, MK_LBUTTON, point);
        SendMessageW(editor, WM_LBUTTONUP, 0, point);
    }
    Check(SendMessageW(editor, SCI_GETSELECTIONSTART, 0, 0) == 12 &&
          SendMessageW(editor, SCI_GETSELECTIONEND, 0, 0) == 16, "Double-click must select only idea.");
    DestroyWindow(editor);
    Scintilla_ReleaseResources();
}

void RoundTrip(const char* name, std::string text, Encoding encoding,
               std::size_t longestLine, int eolMode, bool writeBom = true) {
    const auto path = std::filesystem::path(name);
    const auto saved = SaveText(path, text, encoding, writeBom);
    if (saved.status != SaveStatus::saved)
        throw std::runtime_error(ToUtf8(saved.error));
    std::string decoded;
    OpenOptions options;
    if (!writeBom || encoding >= Encoding::gb18030)
        options.encoding = encoding;
    const auto result = LoadText(path, Loader(new CaptureLoader(decoded)), options, {}, true);
    if (!result.error.empty())
        throw std::runtime_error(ToUtf8(result.error));
    Check(result.loader != nullptr, "The document did not finish loading.");
    Check(decoded == text, "A round trip changed the document bytes or line endings.");
    Check(result.encoding == encoding, "The selected encoding changed.");
    const bool bomEncoding = encoding == Encoding::utf8Bom || encoding == Encoding::utf16LE ||
                             encoding == Encoding::utf16BE;
    Check(result.hasBom == (bomEncoding && writeBom), "The BOM presence changed.");
    Check(result.eolMode == eolMode, "The first line ending was detected incorrectly.");
    Check(result.longestLine == longestLine, "The longest line did not survive chunk boundaries.");
    std::size_t expectedLines = 1;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\r' || (text[i] == '\n' && (i == 0 || text[i - 1] != '\r')))
            ++expectedLines;
    }
    Check(result.lineCount == expectedLines, "The decoded line count is incorrect.");
    Check(result.viewport && result.viewport->Lines() == expectedLines, "The viewport line index is incorrect.");
    std::filesystem::remove(path);
}

void TestLongLineEdits() {
    std::string text(200'000, 'a');
    text[86'432] = '\t';
    text[199'990] = '\t';
    TextViewportIndex index;
    index.Append(text);
    index.Finish();
    for (std::size_t i = 0; i < 180; ++i) {
        const auto pos = i % 3 == 0 ? text.size() : i % 3 == 1 ? 2048 : 91'234;
        const std::string added = i % 2 ? "中🙂\t" : "x";
        const auto removed = pos == text.size() ? 0 : Utf8Unit(text, pos);
        text.replace(pos, removed, added);
        std::size_t scanned = 0;
        Check(index.EditLine([&](auto from, auto size) {
            scanned += size;
            return std::string_view(text).substr(from, size);
        }, 0, 0, text.size(), pos, removed, added.size()), "Incremental line edit failed.");
        Check(scanned < 12000, "A local edit scanned too many blocks.");
        TextViewportIndex reference;
        reference.Append(text);
        reference.Finish();
        Check(index.MaxWidth() == reference.MaxWidth(), "Tab alignment changed after editing.");
        for (std::size_t col = 0; col < reference.Width(0); col += 1031) {
            const auto byte = reference.ByteAtColumn(text, 0, 0, text.size(), col);
            Check(index.ByteAtColumn(text, 0, 0, text.size(), col) == byte &&
                  index.ColumnAtByte(text, 0, byte) == reference.ColumnAtByte(text, 0, byte),
                  "An edited block lost the source position.");
        }
    }
}

void TestLargeViewport() {
    TestLongLineEdits();
    TextViewportIndex index;
    std::string text = "first\r";
    index.Append(text);
    std::string tail = "\n\t中e\u0301\r";
    for (int line = 0; line < 620; ++line)
        tail += "row\n";
    const auto begin = text.size() + tail.size();
    tail += std::string(200'001, 'a') + "中🙂TAIL";
    index.Append(tail);
    index.Finish();
    text += tail;

    const auto last = index.Lines() - 1;
    Check(last == 622 && index.Width(1) == 7 && index.MaxWidth() == 200'009,
          "Unexpected widths with CRLF, tabs and Unicode.");
    Check(index.ByteAtColumn(text, last, begin, text.size(), 200'003) == begin + 200'004 &&
          index.ByteAtColumn(text, last, begin, text.size(), 200'004) == begin + 200'008 &&
          index.ColumnAtByte(text, begin, begin + 200'008) == 200'005,
          "A far-right seek split a Unicode character or lost its column.");
    const ViewportRows wide(index, 80);
    const ViewportRows narrow(index, 40);
    const ViewportRows unwrapped(index, 0);
    for (const auto* rows : {&wide, &narrow, &unwrapped}) {
        const auto bottom = rows->Locate(index, rows->Total() - 1);
        Check(bottom.line == last && rows->Row(index, bottom.line, bottom.column) == rows->Total() - 1,
              "The scrollbar endpoint did not reach the final row.");
        const auto middle = rows->Locate(index, 413);
        Check(middle.line == 413 && rows->Row(index, middle.line, middle.column) == 413,
              "Seeking across index blocks changed the line.");
    }
    Check(narrow.Total() > wide.Total() && wide.Total() > unwrapped.Total(),
          "Changing the width did not reflow the long line.");

    auto reflow = wide;
    const auto edited = text.find("row\n", text.find("row\n") + 1);
    const std::string replacement = "a\r\nb\n";
    index.ReplaceLines(3, 4, edited, edited + 4, replacement);
    text.replace(edited, 4, replacement);
    reflow.Update(index, 3, 1, 2);
    Check(index.Lines() == last + 2 && index.Width(3) == 1 && index.Width(4) == 1,
          "Editing a line did not update the source map.");
    Check(index.ColumnAtByte(text, begin + 1, begin + 200'009) == 200'005,
          "A line edit left a stale checkpoint in the following text.");
    Check(reflow.Total() == wide.Total() + 1, "Split line did not extend the scrollbar.");
    const std::string expanded(400, 'z');
    const auto finalBegin = begin + 1;
    text.replace(finalBegin, 200'001, expanded);
    const auto finalLine = index.Lines() - 1;
    index.ReplaceLines(finalLine, index.Lines(), finalBegin, finalBegin + 200'001 + std::string("中🙂TAIL").size(),
                       std::string_view(text).substr(finalBegin));
    reflow.Update(index, finalLine, 1, 1);
    const ViewportRows rebuilt(index, 80);
    Check(reflow.Total() == rebuilt.Total() && index.MaxWidth() == 408 &&
          reflow.Locate(index, reflow.Total() - 1).line == finalLine,
          "Replacing the longest line left stale dimensions.");
}

void TestLogFollow() {
    const auto path = std::filesystem::path("live-append-test.log");
    const auto append = [&](std::string_view bytes) {
        std::ofstream file(path, std::ios::app | std::ios::binary);
        file << bytes;
        Check(file.good(), "append failed");
    };
    std::ofstream(path, std::ios::binary) << "old\r\n";
    std::string text;
    auto loaded = LoadText(path, Loader(new CaptureLoader(text, [&] { append("start "); })),
                           {}, {}, true, 0, true);
    Check(loaded.loader && text == "old\r\n", "Opening a growing file must stop at its original size.");
    LogCursor cursor{loaded.source, loaded.rawTail};
    Check(CheckFile(path, cursor, loaded.encoding, false).change == DiskChange::reload, "activation check");
    const auto next = [&] {
        auto update = CheckFile(path, cursor, loaded.encoding, true);
        if (update.change == DiskChange::appended)
            cursor = update.cursor;
        return update;
    };
    Check(next().text == "start ", "lost data during initial load");
    append("\xe4\xb8");
    Check(next().change == DiskChange::unchanged, "partial UTF-8 must wait");
    append("\xad\n");
    Check(next().text == "中\n", "split UTF-8");
    append(std::string(300000, 'a'));
    auto burst = next();
    Check(burst.more && burst.text.size() + next().text.size() == 300000, "bounded catch-up");
    Check(next().change == DiskChange::unchanged, "duplicate append");
    std::ofstream(path, std::ios::binary) << std::string(310000, 'b');
    Check(next().change == DiskChange::reload, "truncate and regrow");
    std::ofstream(path, std::ios::binary) << "new";
    Check(next().change == DiskChange::reload, "truncate");
    Check(SaveText(path, std::string(320000, 'c'), Encoding::utf8).status == SaveStatus::saved, "rotate");
    Check(next().change == DiskChange::reload, "new file identity");
    std::filesystem::remove(path);
    Check(next().change == DiskChange::missing, "delete");
    std::size_t consumed = 0;
    Check(DecodeAppend(std::string_view("\x3d\xd8", 2), Encoding::utf16LE, consumed).empty() &&
          consumed == 0, "partial UTF-16");
    Check(DecodeAppend(std::string_view("\x3d\xd8\x00\xde", 4), Encoding::utf16LE, consumed) == "😀" &&
          consumed == 4, "UTF-16 surrogate pair");

    std::string initial;
    TextViewportIndex index;
    for (int i = 0; i < 5000; ++i) initial += "中abcd\n";
    index.Append(initial);
    index.Finish();
    ViewportRows rows(index, 3);
    const auto prior = index.Lines();
    index.ReplaceLines(prior - 1, prior, initial.size(), initial.size(), "abcdefg\nab\n");
    rows.Update(index, prior - 1, 1, 3);
    const ViewportRows rebuilt(index, 3);
    Check(rows.Total() == rebuilt.Total() && rows.Locate(index, rows.Total() - 1).line == index.Lines() - 1,
          "append should only rebuild the last wrap block");
}

void TestDocumentConflicts() {
    const auto path = std::filesystem::path("document-conflict.txt");
    const auto copy = std::filesystem::path("document-conflict-copy.txt");
    const auto link = std::filesystem::path("document-conflict-link.txt");
    std::filesystem::remove(copy);
    std::filesystem::remove(link);
    const auto write = [&](std::string_view bytes) {
        Check(SaveText(path, bytes, Encoding::utf8Bom).status == SaveStatus::saved,
              "Could not write the external file version.");
    };
    const auto read = [](const std::filesystem::path& input) {
        std::string text;
        auto result = LoadText(input, Loader(new CaptureLoader(text)), {}, {});
        Check(result.loader != nullptr, "Could not read the test file version.");
        return std::pair{std::move(result), std::move(text)};
    };
    write("original");
    const auto original = DocumentPath::Inspect(path);
    const auto alias = DocumentPath::Inspect(std::filesystem::current_path() / "." / path);
    DocumentFile document;
    document.BeginOpen(original, {});
    Check(document.Matches(alias), "A pending open allowed a duplicate document.");
    const auto [loaded, loadedText] = read(path);
    document.Opened(loaded);
    Check(loadedText == "original" && document.Matches(alias) &&
          document.TextEncoding() == Encoding::utf8Bom && document.HasBom(),
          "Opening the file lost its identity, content, or encoding.");
    std::error_code linkError;
    std::filesystem::create_hard_link(path, link, linkError);
    if (!linkError) {
        Check(document.Matches(DocumentPath::Inspect(link)), "A hard-link alias allowed a duplicate document.");
        std::filesystem::remove(link);
        const auto afterLink = read(path);
        document.BeginOpen(original, {});
        document.Opened(afterLink.first);
    }

    write("external");
    const auto destination = DocumentPath::Inspect(path);
    const auto conflict = document.Save(destination, "local edit");
    Check(conflict.status == SaveStatus::conflict && read(path).second == "external" &&
          document.Current().path == original.path &&
          !document.Current().snapshot.Matches(conflict.snapshot),
          "A conflicting save changed the disk or advanced the document's saved baseline.");
    write("another edit");
    Check(document.Save(destination, "local edit", &conflict.snapshot).status == SaveStatus::conflict &&
          read(path).second == "another edit", "An overwrite confirmation accepted a newer unseen change.");
    const auto newest = DocumentPath::Inspect(path);
    Check(document.Save(newest, "local edit", &newest.snapshot).status == SaveStatus::saved &&
          read(path).second == "local edit", "Explicit overwrite did not save the local edits.");
    Check(document.Save(DocumentPath::Inspect(path), "next save").status == SaveStatus::saved,
          "Saving again conflicted with the editor's own write.");

    write("reload this");
    const auto reloaded = read(path);
    document.BeginOpen(DocumentPath::Inspect(path), {});
    document.Opened(reloaded.first);
    Check(reloaded.second == "reload this" && document.Current().snapshot.Matches(reloaded.first.source),
          "Reload did not adopt the disk version.");
    {
        std::ofstream external(path, std::ios::binary | std::ios::app);
        external << " with appended content";
    }
    Check(document.Save(DocumentPath::Inspect(path), "local").status == SaveStatus::conflict &&
          read(path).second == "reload this with appended content", "An in-place edit was overwritten.");
    Check(document.Save(DocumentPath::Inspect(copy), "save separately").status == SaveStatus::saved &&
          read(path).second == "reload this with appended content" && read(copy).second == "save separately" &&
          read(copy).first.hasBom && document.Matches(DocumentPath::Inspect(copy)),
          "Save As overwrote the source or lost the new identity or encoding.");

    std::filesystem::remove(copy);
    const auto deleted = DocumentPath::Inspect(copy);
    const auto deletion = document.Save(deleted, "recreate");
    Check(deletion.status == SaveStatus::conflict && deletion.snapshot.status == FileStatus::missing &&
          !std::filesystem::exists(copy), "Save silently recreated an externally deleted file.");
    document.BeginOpen(deleted, {});
    document.OpenFailed();
    Check(document.Current().path == deleted.path && document.FailedPath() == deleted.path,
          "A failed reload discarded the previous document identity.");
    Check(document.Save(deleted, "recreate", &deletion.snapshot).status == SaveStatus::saved &&
          read(copy).second == "recreate", "Explicit overwrite could not recreate the deleted file.");
    DocumentFile untitled;
    Check(untitled.Save(deleted, "local new file").status == SaveStatus::conflict &&
          read(copy).second == "recreate", "First save overwrote a file created after choosing the destination.");

    std::string duringLoad;
    const auto changedWhileReading = LoadText(path, Loader(new CaptureLoader(duringLoad, [&] {
        std::ofstream external(path, std::ios::binary | std::ios::app);
        external << " and another edit";
        Check(static_cast<bool>(external), "Could not change the file during the test load.");
    })), {}, {});
    Check(!changedWhileReading.loader && !changedWhileReading.error.empty() &&
          read(path).second == "reload this with appended content and another edit",
          "A file version that changed during the read was accepted.");
    std::filesystem::remove(path);
    std::filesystem::remove(copy);
}

void TestEncodingConversion() {
    const std::filesystem::path file = "convert-encoding.txt";
    std::filesystem::remove(file);
    DocumentFile document;
    const auto sample = ToUtf8(L"中国\r\n🙂");
    const auto target = DocumentPath::Inspect(file);
    const auto conversion = document.Save(target, sample, nullptr, Encoding::utf16LE);
    Check(conversion.status == SaveStatus::saved && document.TextEncoding() == Encoding::utf16LE &&
          document.HasBom(), "Explicit UTF-16 conversion did not update document metadata.");
    std::string text;
    const auto loaded = LoadText(file, Loader(new CaptureLoader(text)), {}, {});
    Check(loaded.loader && loaded.encoding == Encoding::utf16LE && loaded.hasBom && text == sample,
          "The converted UTF-16 file did not round-trip.");
    Check(document.Save(DocumentPath::Inspect(file), sample, nullptr, Encoding::windows1252).status ==
          SaveStatus::failed && document.TextEncoding() == Encoding::utf16LE &&
          document.Current().snapshot.Matches(SnapshotFile(file)), "A failed conversion changed the target.");
    Check(document.Save(DocumentPath::Inspect(file), sample, nullptr, Encoding::utf8).status ==
          SaveStatus::saved && !document.HasBom(), "UTF-8 conversion retained the UTF-16 BOM.");
    std::ifstream input(file, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    Check(bytes == sample, "UTF-8 conversion wrote unexpected bytes.");
    input.close();
    std::filesystem::remove(file);
}

void TestBinaryNavigation() {
    const std::filesystem::path file = "binary-navigation.bin";
    std::string bytes(128 * 1024, '\0');
    bytes.replace(binaryPageSize - 1, 4, "AbCD");
    bytes.replace(64 * 1024 - 2, 4, "aBcD");
    {
        std::ofstream output(file, std::ios::binary | std::ios::trunc);
        output.write(bytes.data(), bytes.size());
        Check(static_cast<bool>(output), "Could not create binary search fixture.");
    }
    const auto search = [&](std::uint64_t start, bool backwards, bool exact, bool countAll) {
        return SearchBinary(file, "AbCD", bytes.size(), start, backwards, exact, countAll, {});
    };
    Check(search(0, false, true, false).offset == binaryPageSize - 1,
          "A match crossing a hex page was missed.");
    Check(search(binaryPageSize, false, false, false).offset == 64 * 1024 - 2,
          "Search did not continue after the preceding page.");
    Check(SearchBinary(file, "aBcD", bytes.size(), 0, false, true, false, {}).offset == 64 * 1024 - 2,
          "A forward match crossing a read block was missed.");
    Check(search(bytes.size(), true, false, false).offset == 64 * 1024 - 2 &&
          search(0, true, true, false).wrapped, "Backward binary search or wrap failed.");
    Check(search(0, false, false, true).count == 2 && search(0, false, true, true).count == 1,
          "Binary counting or case matching failed.");
    Check(ParseHexBytes("00 aB FF") == std::string("\x00\xab\xff", 3) && !ParseHexBytes("ABC") &&
          ParseByteOffset(L"0x1001") == 4097 && ParseByteOffset(L"4097") == 4097 &&
          !ParseByteOffset(L"18446744073709551616"), "Binary inputs were parsed incorrectly.");
    const auto index = IndexBinaryMatches(file, "AbCD", bytes.size(), false, {});
    Check(!index.failed && index.total == 2 &&
          RankBinaryMatch(file, "AbCD", bytes.size(), false, 64 * 1024 - 2, index) == 2,
          "Binary match ordinal is incorrect across blocks.");
    const auto dense = IndexBinaryMatches(file, std::string(2, '\0'), bytes.size(), true, {});
    const auto offsetAfterBlock = 64 * 1024 + 10;
    Check(RankBinaryMatch(file, std::string(2, '\0'), bytes.size(), true, offsetAfterBlock, dense) ==
              offsetAfterBlock + 1 - 10,
          "Binary match ordinal missed overlapping matches across blocks.");
    std::string lastRows;
    Check(ReadHexPage(file, bytes.size() - 32, lastRows, 32) &&
          lastRows.starts_with("000000000001FFE0") && lastRows.find("\n000000000001FFF0") != std::string::npos,
          "A bounded hex viewport missed the last rows.");
    for (std::uint64_t offset = 0; offset < binaryPageSize; ++offset)
        Check(HexCellOffset(HexCellPosition(offset)) == offset, "Hex cursor does not map to the corresponding byte.");
    std::filesystem::remove(file);
}

void TestLargeRecovery() {
    const auto directory = std::filesystem::current_path() /
        (L"stream-test-" + std::to_wstring(GetCurrentProcessId()));
    constexpr std::size_t size = 65 * 1024 * 1024;
    constexpr auto position = 256 * 1024 - 1;
    const ViewPosition view{size + 2, 42, 12, 1ull << 34};
    {
        SessionStore store(directory);
        RecoveryDraft note, large;
        note.documentId = 1;
        note.text = "old";
        large.documentId = 2;
        large.base = {10, size, size, 0};
        large.view = view;
        const auto owner = GetCurrentThreadId();
        BackgroundWriter<bool> writer;
        const TextSource source{size, [owner](std::size_t, std::span<char> bytes) {
            if (GetCurrentThreadId() != owner || bytes.size() > 256 * 1024 + 1)
                return false;
            std::ranges::fill(bytes, 'x');
            return true;
        }};
        const auto window = CreateWindowW(L"STATIC", L"", WS_POPUP, 0, 0, 10, 10,
                                           nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        Check(window != nullptr, "Could not create the writer message target.");
        large.snapshot = {size, [&](std::size_t offset, std::span<char> bytes) {
            return GetCurrentThreadId() != owner && writer.Read(source, offset, bytes);
        }};
        writer.Start(window, WM_APP, [&] { return store.WriteDrafts({note, large}, 1); });
        Check(writer.Wait() && store.HasBase(10), "A large draft was not streamed from the owner thread.");
        DestroyWindow(window);

        large.snapshot = {};
        large.base.suffix = size;
        large.base.Edit(position, 0, size - 1);
        large.text = "将要";
        large.base.Edit(position, large.text.size(), size - 1 + large.text.size());
        Check(large.base.prefix == position && large.base.suffix == size - position - 1 &&
              store.WriteDrafts({note, large}, 1), "Incremental draft did not reuse its snapshot.");

        note.text = "oldnew";
        large.base = {11, size, size, 0};
        large.snapshot = {size, [](std::size_t, std::span<char>) { return false; }};
        Check(!store.WriteDrafts({note, large}, 1), "An interrupted draft reported success.");
    }
    SessionStore reopened(directory);
    auto states = reopened.ReadRecoveries();
    Check(states.size() == 1 && states[0].active == 1 && states[0].drafts.size() == 2 &&
          states[0].drafts[0].text == "oldnew", "A failed large draft blocked another document.");
    const auto& draft = states[0].drafts[1];
    Check(draft.view == view && draft.base.id == 10 && draft.text == "将要" &&
          std::filesystem::file_size(states[0].file) < 1024, "Lost view or copied a large snapshot into the journal.");
    std::string restored;
    const auto result = LoadDraft(draft, Loader(new CaptureLoader(restored)));
    Check(result.loader && result.viewport && restored.size() == size + 5 &&
          restored.substr(position - 1, 8) == "x将要x" && result.viewport->Width(0) == size + 3 &&
          restored.back() == 'x', "UTF-8 edit at a block boundary failed to recover.");
    std::filesystem::resize_file(draft.backing, 1);
    Check(!LoadDraft(draft, Loader(new CaptureLoader(restored))).loader, "Accepted a truncated draft.");
    Check(reopened.RemoveRecovery(states[0]) && !std::filesystem::exists(draft.backing),
          "Removed journal left a document snapshot behind.");
    reopened.Finish();
    Check(std::filesystem::remove(directory), "Unexpected files left after recovery.");
}

void TestSessionRecovery() {
    GUID id{};
    wchar_t name[40]{};
    Check(SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id, name, 40), "Could not create test directory name.");
    const auto directory = std::filesystem::current_path() / (std::wstring(L"session-test-") + name);
    struct Cleanup {
        std::filesystem::path directory;
        ~Cleanup() {
            std::error_code error;
            for (auto it = std::filesystem::directory_iterator(directory, error);
                 !error && it != std::filesystem::directory_iterator(); it.increment(error)) {
                std::error_code ignored;
                std::filesystem::remove(it->path(), ignored);
            }
            std::filesystem::remove(directory, error);
        }
    } cleanup{directory};
    const auto source = directory / L"草稿.cpp";
    const auto other = directory / L"other.bin";
    {
        SessionStore running(directory);
        const WorkspaceSession state{1, {{source, {Encoding::gb18030}, Language::cpp, {35, 12, 8, 26}},
                                         {other, {{}, true}, Language::powerShell}}};
        Check(running.WriteSession(state) && running.WriteRecent({other, source}), "Could not save session metadata.");
        const std::vector<SearchHistoryEntry> history{{L"(中文)\r\n(🙂)", SearchMode::regex, true, false, false, false},
                                                      {L"00 FF", SearchMode::literal, false, false, false, true}};
        Check(running.WriteSearchHistory(history), "Could not save search history.");
        const std::string draft("x\0y", 3);
        RecoveryDraft clean;
        clean.source = other;
        clean.clean = true;
        clean.options.binary = true;
        Check(running.WriteDrafts({{source, Encoding::utf16BE, true, SC_EOL_LF, Language::cpp, draft},
                                  {{}, Encoding::utf8, false, SC_EOL_CR, {}, "", 7}, clean}, 1),
              "Could not save edited and empty drafts.");
        SessionStore concurrent(directory);
        const auto session = concurrent.ReadSession();
        Check(session.active == 1 && session.tabs.size() == 2 && session.tabs[0].path == source &&
              session.tabs[0].view == ViewPosition{35, 12, 8, 26} &&
              session.tabs[0].options.encoding == Encoding::gb18030 && session.tabs[0].language == Language::cpp &&
              session.tabs[1].options.binary && session.tabs[1].language == Language::powerShell &&
              concurrent.ReadRecent() == std::vector{other, source},
              "Session tab order, mode, recent files, or active tab failed to round-trip.");
        Check(concurrent.ReadRecoveries().empty(), "A live workspace was offered as a crash recovery.");
        Check(concurrent.ReadSearchHistory() == history, "Shared search history lost text, mode or flags.");
        concurrent.Finish();
    }
    SessionStore reopened(directory);
    auto recovered = reopened.ReadRecoveries();
    Check(recovered.size() == 1 && recovered[0].drafts.size() == 3 && recovered[0].active == 1 &&
          recovered[0].drafts[0].source == source && recovered[0].drafts[0].encoding == Encoding::utf16BE &&
          recovered[0].drafts[0].hasBom && recovered[0].drafts[0].eol == SC_EOL_LF &&
          recovered[0].drafts[0].language == Language::cpp &&
          recovered[0].drafts[0].text == std::string("x\0y", 3) && recovered[0].drafts[1].text.empty() &&
          recovered[0].drafts[1].untitledNumber == 7 && recovered[0].drafts[2].clean &&
          recovered[0].drafts[2].source == other && recovered[0].drafts[2].options.binary,
          "Recovery lost active tab, names, embedded bytes, or the clean tab's open options.");
    SessionStore concurrent(directory);
    Check(concurrent.ReadRecoveries().empty(), "The same recovery was claimed by two live workspaces.");
    Check(reopened.WriteDrafts(recovered[0].drafts), "Could not persist the claimed drafts.");
    reopened.RemoveRecovery(recovered[0]);
    reopened.Finish();
    Check(concurrent.ReadRecoveries().empty(), "A completed recovery was still offered.");
    concurrent.Finish();
}

void TestPortablePreferences() {
    GUID id{};
    wchar_t name[40]{};
    Check(SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id, name, 40), "Could not name the test profile.");
    const auto directory = std::filesystem::current_path() / (std::wstring(L"portable-test-") + name);
    const auto registry = std::wstring(L"Software\\FEditorTest-") + name;
    struct Cleanup {
        std::filesystem::path directory;
        std::wstring subkey;
        HKEY key = nullptr;
        ~Cleanup() {
            if (key)
                RegCloseKey(key);
            RegDeleteTreeW(HKEY_CURRENT_USER, subkey.c_str());
            std::error_code ignored;
            std::filesystem::remove(directory / L"settings.ini", ignored);
            std::filesystem::remove(directory, ignored);
        }
    } cleanup{directory, registry};
    Check(ReadEditorSettings(directory).chineseFontFace == L"Microsoft YaHei",
          "Default Chinese font must not depend on Latin font fallback.");
    std::filesystem::create_directories(directory);
    const auto profile = directory / L"settings.ini";
    Check(SaveText(profile, "[Editor]\r\nFontFace=@宋体\r\nChineseFontFace=@Microsoft YaHei UI Light\r\n",
                   Encoding::utf16LE).status == SaveStatus::saved, "Could not write legacy font settings.");
    const auto legacy = ReadEditorSettings(directory);
    Check(legacy.fontFace == L"宋体" && legacy.chineseFontFace == L"Microsoft YaHei UI Light",
          "A vertical font alias survived loading or lost its family or weight.");
    auto vertical = legacy;
    vertical.chineseFontFace = L"@微软雅黑";
    Check(SaveEditorSettings(directory, vertical), "Could not normalize a vertical font on save.");
    wchar_t savedFace[LF_FACESIZE]{};
    GetPrivateProfileStringW(L"Editor", L"ChineseFontFace", L"", savedFace, LF_FACESIZE, profile.c_str());
    Check(std::wstring_view(savedFace) == L"微软雅黑", "Saved a vertical CJK font alias.");
    EditorSettings settings;
    settings.wrap = false;
    settings.tabsAtBottom = true;
    settings.floatingSearch = false;
    settings.fontFace = L"测试字体";
    settings.chineseFontFace = L"微软雅黑";
    settings.fontSize = 15;
    settings.zoomPercent = 140;
    settings.enhancedPreview = false;
    settings.spaces = settings.manualPreview = true;
    settings.pauseFiles = settings.pauseSearches = true;
    settings.newEncoding = Encoding::utf16BE;
    settings.newEol = 2;
    settings.indentWidth = 3;
    settings.uiLanguage = UiLanguage::simplifiedChinese;
    Check(SaveEditorSettings(directory, settings), "Could not write portable settings.");
    const auto restored = ReadEditorSettings(directory);
    Check(!restored.wrap && restored.tabsAtBottom && !restored.floatingSearch && restored.fontFace == settings.fontFace &&
          restored.chineseFontFace == settings.chineseFontFace &&
          restored.fontSize == 15 && restored.zoomPercent == 140 &&
          restored.spaces && restored.manualPreview && !restored.enhancedPreview && restored.pauseFiles && restored.pauseSearches &&
          restored.newEncoding == Encoding::utf16BE && restored.newEol == 2 && restored.indentWidth == 3 &&
          restored.uiLanguage == UiLanguage::simplifiedChinese,
          "Portable settings lost font, language or view preferences.");
    SetUiLanguage(restored.uiLanguage);
    Check(std::wstring_view(Tr(L"Search canceled")) == L"已取消查找" &&
          TrFormat(L"Save changes to {}?", L"日志.txt") == L"是否保存对“日志.txt”的修改？",
          "Chinese lookup or formatted translations failed.");
    SetUiLanguage(UiLanguage::english);
    Check(std::wstring_view(Tr(L"Search canceled")) == L"Search canceled", "English fallback failed.");

    Check(RegCreateKeyExW(HKEY_CURRENT_USER, registry.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS,
                         nullptr, &cleanup.key, nullptr) == ERROR_SUCCESS, "Could not create the isolated registry test key.");
    const auto binary = directory / L"Folder with space" / L"FEditor.exe";
    Check(SetExplorerMenu(false, {}, L"", cleanup.key) == ERROR_SUCCESS, "Removing an absent shell verb failed.");
    Check(SetExplorerMenu(true, binary, L"用 FEditor 打开", cleanup.key) == ERROR_SUCCESS &&
          SetExplorerMenu(true, binary, L"用 FEditor 打开", cleanup.key) == ERROR_SUCCESS &&
          ExplorerMenuInstalled(cleanup.key), "Registering the same shell verb twice failed.");
    wchar_t command[1024]{};
    DWORD bytes = sizeof(command);
    Check(RegGetValueW(cleanup.key, L"Software\\Classes\\*\\shell\\FEditor.Open\\command", nullptr,
                       RRF_RT_REG_SZ, nullptr, command, &bytes) == ERROR_SUCCESS &&
          command == (L"\"" + binary.wstring() + L"\" \"%1\""), "The Explorer command lost path quoting.");
    Check(SetExplorerMenu(false, {}, L"", cleanup.key) == ERROR_SUCCESS &&
          SetExplorerMenu(false, {}, L"", cleanup.key) == ERROR_SUCCESS && !ExplorerMenuInstalled(cleanup.key),
          "Removing the shell verb twice did not leave an absent key.");
}
}

int main(int argc, char** argv) {
    try {
        if (argc > 1 && std::string_view(argv[1]) == "--log-follow") {
            TestLogFollow();
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--document-conflicts") {
            TestDocumentConflicts();
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--encoding-conversion") {
            TestEncodingConversion();
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--binary-navigation") {
            TestBinaryNavigation();
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--large-recovery") {
            TestLargeRecovery();
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--session-recovery") {
            TestSessionRecovery();
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--portable-preferences") {
            TestPortablePreferences();
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--large-viewport") {
            TestLargeViewport();
            return 0;
        }
        if (argc > 1 && std::string_view(argv[1]) == "--word-selection") {
            TestMixedScriptWordSelection();
            return 0;
        }
        constexpr std::size_t block = 256 * 1024;
        const auto emoji = ToUtf8(L"🙂");
        const auto mixed = ToUtf8(L"中文\r\nsecond\nthird\rend");
        RoundTrip("utf8-boundary.txt", std::string(block - 1, 'x') + emoji + "\r\n" + mixed,
                  Encoding::utf8, block - 1 + emoji.size(), SC_EOL_CRLF);
        RoundTrip("crlf-boundary.txt", std::string(block - 1, 'x') + "\r\n" + mixed,
                  Encoding::utf8, block - 1, SC_EOL_CRLF);
        RoundTrip("utf8-bom.txt", mixed, Encoding::utf8Bom, 6, SC_EOL_CRLF);
        for (const auto encoding : {Encoding::utf16LE, Encoding::utf16BE}) {
            const auto prefix = block / 2 - 2;
            RoundTrip("utf16-boundary.txt", std::string(prefix, 'x') + emoji + "\n" + mixed,
                      encoding, prefix + emoji.size(), SC_EOL_LF);
        }
        RoundTrip("gb18030-boundary.txt", std::string(block - 2, 'x') + emoji + "\r" + mixed,
                  Encoding::gb18030, block - 2 + emoji.size(), SC_EOL_CR);
        RoundTrip("utf16-no-bom.txt", mixed, Encoding::utf16LE, 6, SC_EOL_CRLF, false);
        RoundTrip("big5-boundary.txt", std::string(block - 1, 'x') + ToUtf8(L"中文"),
                  Encoding::big5, block + 5, SC_EOL_CRLF);
        RoundTrip("sjis-boundary.txt", std::string(block - 1, 'x') + ToUtf8(L"日本"),
                  Encoding::shiftJis, block + 5, SC_EOL_CRLF);
        RoundTrip("cp949.txt", ToUtf8(L"한글"), Encoding::korean, 6, SC_EOL_CRLF);
        RoundTrip("cp1252.txt", ToUtf8(L"Café €"), Encoding::windows1252, 9, SC_EOL_CRLF);
        RoundTrip("cp1251.txt", ToUtf8(L"Привет"), Encoding::windows1251, 12, SC_EOL_CRLF);
        const auto opaque = std::string("\xef\xbb\xbf\0", 4) + std::string(block * 2, '\x80') +
                            "\xff" + emoji;
        RoundTrip("mixed-bytes.txt", opaque + "\nname=edited", Encoding::mixedUtf8, opaque.size(), SC_EOL_LF);
        RoundTrip("empty.txt", {}, Encoding::utf8, 0, SC_EOL_CRLF);

        const auto binary = std::filesystem::path("binary.bin");
        {
            std::ofstream file(binary, std::ios::binary);
            const std::string prefix(binaryPageSize, '\0');
            file.write(prefix.data(), prefix.size());
            file.write("A\xFF\x00", 3);
        }
        std::string binaryText;
        const auto detected = LoadText(binary, Loader(new CaptureLoader(binaryText)), {}, {});
        Check(detected.binarySize == binaryPageSize + 3 && binaryText.empty(),
              "Binary detection passed bytes to the text loader.");
        Check(ReadHexPage(binary, binaryPageSize, binaryText) &&
              binaryText.starts_with("0000000000001000  41 FF 00") &&
              binaryText.find("|A..") != std::string::npos, "Binary page lost offsets or byte values.");
        std::filesystem::remove(binary);

        const auto path = std::filesystem::path("invalid.txt");
        Check(SaveText(path, "original\r\n", Encoding::utf8).status == SaveStatus::saved,
              "Could not create the original file.");
        Check(SaveText(path, "\xFF", Encoding::utf16LE).status == SaveStatus::failed,
              "Malformed UTF-8 was saved as UTF-16.");
        Check(SaveText(path, emoji, Encoding::windows1252).status == SaveStatus::failed,
              "A legacy save substituted characters.");
        std::string original;
        const auto unchanged = LoadText(path, Loader(new CaptureLoader(original)), {}, {});
        Check(unchanged.loader && original == "original\r\n", "A failed save replaced the original file.");
        std::filesystem::remove(path);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
