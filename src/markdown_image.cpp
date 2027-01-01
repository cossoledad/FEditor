#include "markdown_image.h"
#include "text_io.h"

#include <windows.h>
#include <wincodec.h>
#include <wincrypt.h>
#include <wrl/client.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <memory>
#include <vector>

namespace {
using Microsoft::WRL::ComPtr;
using Path = std::filesystem::path;

Path LocalImage(const Path& directory, std::string_view url) {
    if (url.empty() || url.size() > 4096)
        return {};
    std::string decoded;
    for (std::size_t i = 0; i < url.size(); ++i) {
        char c = url[i];
        if (c == '%' && i + 2 < url.size()) {
            unsigned value = 0;
            const auto end = url.data() + i + 3;
            if (std::from_chars(end - 2, end, value, 16).ptr == end) {
                c = static_cast<char>(value);
                i += 2;
            }
        }
        if (static_cast<unsigned char>(c) < 32)
            return {};
        decoded.push_back(c == '\\' ? '/' : c);
    }
    if (decoded.starts_with("file:///"))
        decoded.erase(0, 8);
    if (decoded.starts_with('/') || decoded.find(':', 2) != std::string::npos)
        return {};
    auto path = Path(ToWide(decoded));
    if (!path.is_absolute()) {
        if (directory.empty() || path.has_root_name() || path.has_root_directory() || decoded.find(':') != std::string::npos)
            return {};
        path = directory / path;
    }
    path = path.lexically_normal();
    const auto root = path.root_path().wstring();
    if (root.size() != 3 || root[1] != L':' || path.wstring().find(L':', 2) != std::wstring::npos)
        return {};
    const auto drive = GetDriveTypeW(root.c_str());
    if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE && drive != DRIVE_RAMDISK)
        return {};
    // Reject network shares, device paths and junctions before decoding.
    Path checked = root;
    for (const auto& part : path.relative_path()) {
        checked /= part;
        const auto attributes = GetFileAttributesW(checked.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE)))
            return {};
    }
    return path;
}

const GUID* Container(const Path& path) {
    const auto ext = path.extension().wstring();
    if (!_wcsicmp(ext.c_str(), L".png")) return &GUID_ContainerFormatPng;
    if (!_wcsicmp(ext.c_str(), L".jpg") || !_wcsicmp(ext.c_str(), L".jpeg")) return &GUID_ContainerFormatJpeg;
    if (!_wcsicmp(ext.c_str(), L".gif")) return &GUID_ContainerFormatGif;
    if (!_wcsicmp(ext.c_str(), L".bmp")) return &GUID_ContainerFormatBmp;
    return nullptr;
}

struct Apartment {
    HRESULT status = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~Apartment() { if (SUCCEEDED(status)) CoUninitialize(); }
};
}

static bool ReadImage(const Path& directory, std::string_view url, const GUID*& container, std::vector<BYTE>& encoded,
                      bool allowSvg = false) {
    Path path;
    try {
        path = LocalImage(directory, url);
    } catch (const std::exception&) {
        return false;
    }
    container = Container(path);
    if (!container && (!allowSvg || path.empty() || _wcsicmp(path.extension().c_str(), L".svg")))
        return false;
    const auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                  OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    const auto close = [](HANDLE handle) { CloseHandle(handle); };
    std::unique_ptr<void, decltype(close)> owner(file, close);
    LARGE_INTEGER length{};
    if (GetFileType(file) != FILE_TYPE_DISK || !GetFileSizeEx(file, &length) ||
        length.QuadPart < 8 || length.QuadPart > (container ? 8 : 1) * 1024 * 1024)
        return false;

    encoded.resize(length.LowPart);
    DWORD read = 0;
    if (!ReadFile(file, encoded.data(), length.LowPart, &read, nullptr) || read != length.LowPart)
        return false;
    return true;
}

std::string PdfImage(const Path& directory, std::string_view url, unsigned& pixels, std::size_t& bytes) {
    std::vector<BYTE> encoded;
    const GUID* container{};
    if (!bytes || !pixels || !ReadImage(directory, url, container, encoded, true) || encoded.size() > bytes)
        return {};
    const auto size = static_cast<DWORD>(encoded.size());
    UINT w{}, h{};
    // SVG is decoded only as a non-interactive image. The document never
    // sees its markup. Bitmap dimensions are checked before browser decode.
    if (container) {
        Apartment com;
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
            FAILED(factory->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(encoded.data(), size)) ||
            FAILED(factory->CreateDecoder(*container, &GUID_VendorMicrosoft, &decoder)) ||
            FAILED(decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand)) ||
            FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&w, &h)) || !w || !h ||
            w > 16384 || h > 16384 || w*h > 16 * 1024 * 1024 || w*h > pixels)
            return {};
    }
    const char* type = !container ? "svg+xml" : container == &GUID_ContainerFormatPng ? "png" : container == &GUID_ContainerFormatJpeg ?
        "jpeg" : container == &GUID_ContainerFormatGif ? "gif" : "bmp";
    std::string uri = std::string("data:image/") + type + ";base64,";
    const auto start = uri.size();
    DWORD length = ((size + 2) / 3) * 4 + 1;
    uri.resize(start + length);
    if (!CryptBinaryToStringA(encoded.data(), size, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
                              uri.data() + start, &length))
        return {};
    uri.resize(start + length);
    pixels -= w*h;
    bytes -= size;
    return uri;
}

bool MarkdownImages::Append(std::string& rtf, const Path& directory, std::string_view url,
                            int widthTwips, int dpi, int minLineTwips) {
    if (++attempts_ > 32 || !remainingPixels_ || widthTwips < 60)
        return false;
    std::vector<BYTE> encoded;
    const GUID* container{};
    if (!ReadImage(directory, url, container, encoded))
        return false;
    return Decode(rtf, container, encoded, widthTwips, dpi, minLineTwips);
}

bool MarkdownImages::AppendPng(std::string& rtf, std::span<const BYTE> png, int widthTwips, int dpi, int minLineTwips) {
    if (++attempts_ > 32 || !remainingPixels_ || widthTwips < 60 || png.empty() || png.size() > 1024 * 1024)
        return false;
    return Decode(rtf, &GUID_ContainerFormatPng, png, widthTwips, dpi, minLineTwips);
}

bool MarkdownImages::Decode(std::string& rtf, const GUID* container, std::span<const BYTE> encoded,
                            int widthTwips, int dpi, int minLineTwips) {
    Apartment com;
    if (FAILED(com.status) && com.status != RPC_E_CHANGED_MODE)
        return false;
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    UINT originalWidth = 0, originalHeight = 0;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(encoded.data()), static_cast<DWORD>(encoded.size()))))
        return false;

    if (FAILED(factory->CreateDecoder(*container, &GUID_VendorMicrosoft, &decoder)) ||
        FAILED(decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&originalWidth, &originalHeight)) ||
        !originalWidth || !originalHeight || originalWidth > 16384 || originalHeight > 16384 ||
        originalWidth * originalHeight > 16 * 1024 * 1024)
        return false;
    const auto scale = std::min({1.0, widthTwips * dpi / (1440.0 * originalWidth),
        static_cast<double>(maxHeight) / originalHeight, std::sqrt(524288.0 / (originalWidth * originalHeight))});
    const auto w = std::max(1u, static_cast<UINT>(originalWidth * scale));
    const auto h = std::max(1u, static_cast<UINT>(originalHeight * scale));
    const auto stride = (3 * w + 3) & ~3u;
    if (w * h > remainingPixels_ || rtf.size() + stride * h > 3500 * 1024)
        return false;
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(frame.Get(), w, h, WICBitmapInterpolationModeLinear)) ||
        FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr,
                                     0, WICBitmapPaletteTypeCustom)))
        return false;
    std::vector<BYTE> pixels(w * h * 4);
    if (FAILED(converter->CopyPixels(nullptr, w * 4, static_cast<UINT>(pixels.size()), pixels.data())))
        return false;

    // Embed a bounded, decoded bitmap. No path, encoded source or object
    // supplied by the document is ever passed through to Rich Edit.
    BITMAPINFOHEADER header{sizeof(header), static_cast<LONG>(w), static_cast<LONG>(h), 1, 24, BI_RGB, stride * h};
    // Multiple line spacing in Rich Edit also multiplies the bitmap height.
    // Keep a text-sized minimum and let taller pictures set their own line height.
    rtf += "\\sl" + std::to_string(minLineTwips) + "\\slmult0";
    rtf += "{\\pict\\dibitmap0\\picw" + std::to_string(w) + "\\pich" + std::to_string(h) +
        "\\picwgoal" + std::to_string(MulDiv(w, 1440, dpi)) + "\\pichgoal" + std::to_string(MulDiv(h, 1440, dpi)) +
        "\\bin" + std::to_string(sizeof(header) + stride * h) + " ";
    rtf.append(reinterpret_cast<const char*>(&header), sizeof(header));
    const auto start = rtf.size();
    rtf.resize(start + stride * h);
    for (UINT y = 0; y < h; ++y) {
        auto out = rtf.data() + start + (h - 1 - y) * stride;
        const auto row = pixels.data() + y * w * 4;
        for (UINT x = 0; x < w; ++x)
            for (UINT c = 0; c < 3; ++c)
                *out++ = static_cast<char>(row[x * 4 + c] + 255 - row[x * 4 + 3]);
    }
    rtf += '}';
    remainingPixels_ -= w * h;
    return true;
}
