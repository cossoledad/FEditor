#include <exception>
#include <fstream>
#include <iostream>
#include <stdexcept>

#include "ILoader.h"
#include "Scintilla.h"
#include "text_io.h"

namespace {
class CaptureLoader final : public Scintilla::ILoader {
public:
    explicit CaptureLoader(std::string& output) : output_(output) {}

    int SCI_METHOD Release() override {
        delete this;
        return 0;
    }
    int SCI_METHOD AddData(const char* bytes, Sci_Position length) override {
        output_.append(bytes, static_cast<std::size_t>(length));
        return SC_STATUS_OK;
    }
    void* SCI_METHOD ConvertToDocument() override { return nullptr; }

private:
    std::string& output_;
};

void Check(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void RoundTrip(const char* name, std::string text, Encoding encoding,
               std::size_t longestLine, int eolMode) {
    const auto path = std::filesystem::path(name);
    const auto saved = SaveText(path, text, encoding);
    if (!saved.empty())
        throw std::runtime_error(ToUtf8(saved));
    std::string decoded;
    const auto result = LoadText(path, Loader(new CaptureLoader(decoded)),
                                 encoding == Encoding::gb18030, {});
    if (!result.error.empty())
        throw std::runtime_error(ToUtf8(result.error));
    Check(result.loader != nullptr, "The document did not finish loading.");
    Check(decoded == text, "A round trip changed the document bytes or line endings.");
    Check(result.encoding == encoding, "The selected encoding changed.");
    Check(result.eolMode == eolMode, "The first line ending was detected incorrectly.");
    Check(result.longestLine == longestLine, "The longest line did not survive chunk boundaries.");
    std::filesystem::remove(path);
}
}

int main() {
    try {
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
        RoundTrip("empty.txt", {}, Encoding::utf8, 0, SC_EOL_CRLF);

        const auto path = std::filesystem::path("invalid.txt");
        Check(SaveText(path, "original\r\n", Encoding::utf8).empty(), "Could not create the original file.");
        Check(!SaveText(path, "\xFF", Encoding::utf16LE).empty(), "Malformed UTF-8 was saved as UTF-16.");
        std::string original;
        const auto unchanged = LoadText(path, Loader(new CaptureLoader(original)), false, {});
        Check(unchanged.loader && original == "original\r\n", "A failed save replaced the original file.");
        std::filesystem::remove(path);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
