#include "document_format.h"
#include "localization.h"

#include <windows.h>
#include <shlwapi.h>
#include <xmllite.h>
#include <wrl/client.h>

#include <vector>

namespace {
using Microsoft::WRL::ComPtr;

// Validate the decoded UTF-8 stream, retaining just one bit per element.
// Never serialize the parsed tree: quotes, entities and CDATA must survive.
bool Inspect(std::string_view text, std::vector<bool>& keep, std::stop_token stop) {
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(text.data()), static_cast<UINT>(text.size())));
    ComPtr<IXmlReaderInput> input;
    ComPtr<IXmlReader> reader;
    if (!stream || FAILED(CreateXmlReaderInputWithEncodingName(stream.Get(), nullptr, L"utf-8", FALSE, nullptr, &input)) ||
        FAILED(CreateXmlReader(__uuidof(IXmlReader), reinterpret_cast<void**>(reader.GetAddressOf()), nullptr)) ||
        FAILED(reader->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit)) ||
        FAILED(reader->SetProperty(XmlReaderProperty_MaxElementDepth, 128)) || FAILED(reader->SetInput(input.Get())))
        return false;

    std::vector<std::size_t> parents;
    XmlNodeType type{};
    HRESULT hr;
    while ((hr = reader->Read(&type)) == S_OK) {
        if (stop.stop_requested())
            return false;
        if (type == XmlNodeType_Element) {
            const auto id = keep.size();
            keep.push_back(false);
            if (!reader->IsEmptyElement()) {
                parents.push_back(id);
                if (reader->MoveToAttributeByName(L"space", L"http://www.w3.org/XML/1998/namespace") == S_OK) {
                    keep[id] = true;
                    reader->MoveToElement();
                }
            }
        } else if (type == XmlNodeType_EndElement) {
            if (parents.empty())
                return false;
            parents.pop_back();
        } else if ((type == XmlNodeType_Text || type == XmlNodeType_CDATA) && !parents.empty()) {
            keep[parents.back()] = true;
        }
    }
    return hr == S_FALSE && parents.empty() && !keep.empty();
}

std::size_t TagEnd(std::string_view text) {
    const auto until = [&](std::string_view delimiter, std::size_t from) {
        const auto pos = text.find(delimiter, from);
        return pos == text.npos ? 0 : pos + delimiter.size();
    };
    if (text.starts_with("<!--")) return until("-->", 4);
    if (text.starts_with("<![CDATA[")) return until("]]>", 9);
    if (text.starts_with("<?")) return until("?>", 2);
    char quote = 0;
    for (std::size_t i = 1; i < text.size(); ++i) {
        if (quote) {
            if (text[i] == quote)
                quote = 0;
        } else if (text[i] == '"' || text[i] == '\'') {
            quote = text[i];
        } else if (text[i] == '>') {
            return i + 1;
        }
    }
    return 0;
}
}

FormatResult FormatXml(std::string_view text, std::string_view eol, std::stop_token stop, int indent) {
    if (indent < 1 || indent > 8)
        indent = jsonIndentWidth;
    std::vector<bool> keep;
    const auto invalid = [] { return FormatResult{{}, Tr(L"Invalid XML or unsupported DTD.")}; };
    if (text.size() > UINT_MAX || !Inspect(text, keep, stop))
        return stop.stop_requested() ? FormatResult{} : invalid();
    std::string result;
    result.reserve(text.size());
    std::vector<bool> preserve{false};
    bool opening = false;
    std::size_t element = 0;
    while (!text.empty()) {
        if (stop.stop_requested())
            return {};
        const auto mark = text.find('<');
        if (mark == text.npos) {
            result += text;
            break;
        }
        const auto gap = text.substr(0, mark);
        text.remove_prefix(mark);
        const auto size = TagEnd(text);
        if (!size)
            return invalid();
        const auto tag = text.substr(0, size);
        const bool close = tag.starts_with("</");
        const bool verbatim = preserve.back() || (opening && close);
        if (close) {
            if (preserve.size() <= 1)
                return invalid();
            preserve.pop_back();
        }
        if (verbatim || gap.find_first_not_of(" \r\n\t") != gap.npos)
            result += gap;
        else if (!result.empty()) {
            result += eol;
            result.append((preserve.size() - 1) * indent, ' ');
        }
        result += tag;
        if (result.size() > 32 * 1024 * 1024)
            return {{}, Tr(L"Formatted XML is too large.")};
        const bool start = !close && !tag.starts_with("<!") && !tag.starts_with("<?");
        opening = start && !tag.ends_with("/>");
        if (start) {
            if (element >= keep.size())
                return invalid();
            if (opening)
                preserve.push_back(preserve.back() || keep[element]);
            ++element;
        }
        text.remove_prefix(size);
    }
    if (element != keep.size() || preserve.size() != 1)
        return invalid();
    return {std::move(result), {}};
}
