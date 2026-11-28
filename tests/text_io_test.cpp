#include <exception>
#include <fstream>
#include <functional>
#include <iostream>
#include <stdexcept>

#include "ILoader.h"
#include "Scintilla.h"
#include "binary_view.h"
#include "document_file.h"
#include "text_io.h"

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
    const auto result = LoadText(path, Loader(new CaptureLoader(decoded)), options, {});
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
    std::filesystem::remove(path);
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
}

int main(int argc, char** argv) {
    try {
        if (argc > 1 && std::string_view(argv[1]) == "--document-conflicts") {
            TestDocumentConflicts();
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
