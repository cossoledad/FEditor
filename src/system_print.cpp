#include "print_document.h"

#include <unknwn.h>
#include <d2d1_1.h>
#include <d2d1_1helper.h>
#include <d3d11.h>
#include <dwrite.h>
#include <DocumentSource.h>
#include <PrintPreview.h>
#include <printmanagerinterop.h>
#include <wincodec.h>
#include <roapi.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Graphics.Printing.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string_view>

#include "editor_fonts.h"
#include "print_layout.h"

namespace {
namespace Printing = winrt::Windows::Graphics::Printing;
namespace Foundation = winrt::Windows::Foundation;
using winrt::check_hresult;
using winrt::com_ptr;

class Graphics {
public:
    void Init(const PrintContent& content) {
        if (context)
            return;
        check_hresult(D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, factory.put()));
        for (const auto driver : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
            const auto hr = D3D11CreateDevice(nullptr, driver, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                nullptr, 0, D3D11_SDK_VERSION, d3d.put(), nullptr, nullptr);
            if (SUCCEEDED(hr))
                break;
        }
        if (!d3d)
            winrt::throw_hresult(E_FAIL);
        check_hresult(factory->CreateDevice(d3d.as<IDXGIDevice>().get(), device.put()));
        check_hresult(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                          reinterpret_cast<IUnknown**>(writer.put())));
        check_hresult(writer->CreateTextFormat(content.font.c_str(), nullptr, DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, std::max(1.0f, content.fontSize),
            L"", format.put()));
        check_hresult(format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));
        check_hresult(format->SetIncrementalTabStop(std::max(1.0f, content.tabWidth)));
        check_hresult(device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, context.put()));
        context->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    }

    com_ptr<ID3D11Device> d3d;
    com_ptr<ID2D1Device> device;
    com_ptr<ID2D1DeviceContext> context;
    com_ptr<IDWriteFactory> writer;
    com_ptr<IDWriteTextFormat> format;
private:
    com_ptr<ID2D1Factory1> factory;
};

struct Paper {
    D2D1_SIZE_F size;
    D2D1_RECT_F area;
    PrintPagination pages;
};

Printing::PrintTaskOptions ReadOptions(IInspectable* native) {
    Foundation::IInspectable value{nullptr};
    winrt::copy_from_abi(value, native);
    return value.as<Printing::PrintTaskOptions>();
}

Paper LayoutPaper(const PrintContent& content, const Printing::PrintTaskOptions& options) {
    const auto page = options.GetPageDescription(1);
    const auto width = page.PageSize.Width, height = page.PageSize.Height;
    if (!std::isfinite(width) || !std::isfinite(height) || width < 1 || height < 1)
        winrt::throw_hresult(E_INVALIDARG);
    const auto& area = page.ImageableRect;
    // Apply the same minimum margins on preview and printed pages.
    const auto left = std::max(36.0f, area.X), top = std::max(36.0f, area.Y);
    const auto right = std::min(width - 36, area.X + area.Width);
    const auto bottom = std::min(height - 36, area.Y + area.Height);
    const auto bounds = right > left && bottom > top ? D2D1::RectF(left, top, right, bottom) :
        D2D1::RectF(std::max(0.0f, area.X), std::max(0.0f, area.Y), std::min(width, area.X + area.Width),
                    std::min(height, area.Y + area.Height));
    if (!(bounds.right > bounds.left && bounds.bottom > bounds.top))
        winrt::throw_hresult(E_INVALIDARG);
    return {{width, height}, bounds, PaginatePrintRows(content.rows.size(), content.width, content.lineHeight,
             bounds.right - bounds.left, bounds.bottom - bounds.top)};
}

std::wstring RowText(const PrintContent& content, const PrintRow& row) {
    const auto bytes = std::string_view(content.utf8).substr(row.begin, row.end - row.begin);
    const auto length = static_cast<int>(std::min<std::size_t>(bytes.size(), INT_MAX));
    const auto wideLength = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), length, nullptr, 0);
    std::wstring text(wideLength, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, bytes.data(), length, text.data(), wideLength);
    for (auto& ch : text) {
        if (content.whitespace && ch == L' ')
            ch = L'·';
        else if (ch < L' ' && ch != L'\t')
            ch = static_cast<wchar_t>(0x2400 + ch);
    }
    if (row.ending)
        text += row.ending;
    return text;
}

void DrawPage(Graphics& graphics, const PrintContent& content, const Paper& paper, std::size_t index) {
    auto& context = graphics.context;
    com_ptr<ID2D1SolidColorBrush> ink, gray;
    check_hresult(context->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::Black), ink.put()));
    check_hresult(context->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::DimGray), gray.put()));
    const auto scale = paper.pages.scale;
    const float width = (paper.area.right - paper.area.left) / scale;
    context->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) *
                          D2D1::Matrix3x2F::Translation(paper.area.left, paper.area.top));
    std::array<com_ptr<ID2D1SolidColorBrush>, 256> brushes;
    const auto first = index * paper.pages.rowsPerPage;
    const auto last = std::min(content.rows.size(), first + paper.pages.rowsPerPage);
    for (auto rowIndex = first; rowIndex < last; ++rowIndex) {
        const auto& row = content.rows[rowIndex];
        const auto y = static_cast<float>(rowIndex - first) * content.lineHeight;
        if (row.lineNumber) {
            const auto number = std::to_wstring(row.lineNumber);
            context->DrawTextW(number.c_str(), static_cast<UINT32>(number.size()), graphics.format.get(),
                               D2D1::RectF(0, y, content.gutter, y + content.lineHeight), gray.get(),
                               D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        const auto text = RowText(content, row);
        if (text.empty())
            continue;
        const float available = std::max(1.0f, width - content.gutter);
        com_ptr<IDWriteTextLayout> layout;
        check_hresult(graphics.writer->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()),
            graphics.format.get(), available, content.lineHeight, layout.put()));
        if (!content.byteStyles.empty()) {
            UINT32 offset = 0;
            for (auto begin = row.begin; begin < row.end;) {
                const auto style = static_cast<unsigned char>(content.byteStyles[begin]);
                auto end = begin + 1;
                while (end < row.end && content.byteStyles[end] == content.byteStyles[begin])
                    ++end;
                const auto length = static_cast<UINT32>(MultiByteToWideChar(CP_UTF8, 0,
                    content.utf8.data() + begin, static_cast<int>(end - begin), nullptr, 0));
                if (length) {
                    const auto range = DWRITE_TEXT_RANGE{offset, length};
                    const auto appearance = content.styles[style];
                    if (appearance.bold)
                        layout->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, range);
                    if (appearance.foreground != RGB(0, 0, 0)) {
                        auto& brush = brushes[style];
                        if (!brush) {
                            const auto color = appearance.foreground;
                            check_hresult(context->CreateSolidColorBrush(D2D1::ColorF(
                                GetRValue(color) / 255.0f, GetGValue(color) / 255.0f, GetBValue(color) / 255.0f),
                                brush.put()));
                        }
                        check_hresult(layout->SetDrawingEffect(brush.get(), range));
                    }
                    offset += length;
                }
                begin = end;
            }
        }
        if (!content.chineseFont.empty()) {
            for (UINT32 i = 0; i < text.size();) {
                const auto ch = static_cast<unsigned>(text[i]);
                const bool pair = ch >= 0xd800 && ch <= 0xdbff && i + 1 < text.size();
                const auto cp = pair ? 0x10000 + ((ch - 0xd800) << 10) + (text[i + 1] - 0xdc00) : ch;
                const UINT32 length = pair ? 2u : 1u;
                if (IsCjkEditorCharacter(cp)) {
                    layout->SetFontFamilyName(content.chineseFont.c_str(), {i, length});
                    layout->SetLocaleName(L"zh-CN", {i, length});
                }
                i += length;
            }
        }
        context->DrawTextLayout({content.gutter, y}, layout.get(), ink.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
}

class NativePrintSource : public winrt::implements<NativePrintSource, Printing::IPrintDocumentSource,
                                                        IPrintDocumentPageSource, IPrintPreviewPageCollection> {
public:
    explicit NativePrintSource(PrintContent content) : content_(std::move(content)) {}

    void ReleasePreview() {
        std::lock_guard lock(mutex_);
        preview_ = nullptr;
    }

    HRESULT __stdcall GetPreviewPageCollection(IPrintDocumentPackageTarget* target,
                                                IPrintPreviewPageCollection** pages) noexcept override {
        if (!target || !pages)
            return E_POINTER;
        *pages = nullptr;
        std::lock_guard lock(mutex_);
        preview_ = nullptr;
        const auto result = target->GetPackageTarget(ID_PREVIEWPACKAGETARGET_DXGI, IID_PPV_ARGS(preview_.put()));
        if (FAILED(result))
            return result;
        return QueryInterface(__uuidof(IPrintPreviewPageCollection), reinterpret_cast<void**>(pages));
    }

    HRESULT __stdcall Paginate(UINT32, ::IInspectable* options) noexcept override try {
        std::lock_guard lock(mutex_);
        if (!preview_)
            return E_UNEXPECTED;
        paper_ = LayoutPaper(content_, ReadOptions(options));
        return preview_->SetJobPageCount(FinalPageCount, static_cast<UINT32>(paper_.pages.pageCount));
    } catch (...) {
        return winrt::to_hresult();
    }

    HRESULT __stdcall MakePage(UINT32 page, float width, float height) noexcept override try {
        std::lock_guard lock(mutex_);
        if (!preview_ || !paper_.size.width)
            return E_UNEXPECTED;
        if (page == 0 || page == UINT_MAX)
            page = 1;
        if (page > paper_.pages.pageCount)
            return E_INVALIDARG;
        graphics_.Init(content_);
        const auto density = std::clamp(std::min(width / paper_.size.width, height / paper_.size.height), 0.2f, 2.5f);
        D3D11_TEXTURE2D_DESC description{};
        description.Width = static_cast<UINT>(std::ceil(paper_.size.width * density));
        description.Height = static_cast<UINT>(std::ceil(paper_.size.height * density));
        description.MipLevels = description.ArraySize = description.SampleDesc.Count = 1;
        description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        description.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        com_ptr<ID3D11Texture2D> texture;
        check_hresult(graphics_.d3d->CreateTexture2D(&description, nullptr, texture.put()));
        const auto surface = texture.as<IDXGISurface>();
        const auto dpi = density * 96;
        const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
            D2D1::PixelFormat(description.Format, D2D1_ALPHA_MODE_IGNORE), dpi, dpi);
        com_ptr<ID2D1Bitmap1> bitmap;
        auto& context = graphics_.context;
        check_hresult(context->CreateBitmapFromDxgiSurface(surface.get(), &properties, bitmap.put()));
        context->SetDpi(dpi, dpi);
        context->SetTarget(bitmap.get());
        context->BeginDraw();
        try {
            context->Clear(D2D1::ColorF(D2D1::ColorF::White));
            DrawPage(graphics_, content_, paper_, page - 1);
        } catch (...) {
            context->EndDraw();
            context->SetTarget(nullptr);
            throw;
        }
        const auto draw = context->EndDraw();
        context->SetTarget(nullptr);
        check_hresult(draw);
        return preview_->DrawPage(page, surface.get(), dpi, dpi);
    } catch (...) {
        return winrt::to_hresult();
    }

    HRESULT __stdcall MakeDocument(::IInspectable* native, IPrintDocumentPackageTarget* target) noexcept override try {
        if (!target)
            return E_POINTER;
        std::lock_guard lock(mutex_);
        const auto options = ReadOptions(native);
        const auto paper = LayoutPaper(content_, options);
        graphics_.Init(content_);
        com_ptr<IWICImagingFactory> imageFactory;
        check_hresult(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                        IID_PPV_ARGS(imageFactory.put())));
        com_ptr<ID2D1PrintControl> print;
        check_hresult(graphics_.device->CreatePrintControl(imageFactory.get(), target, nullptr, print.put()));
        auto& context = graphics_.context;
        context->SetDpi(96, 96);
        const auto sendPage = [&](std::size_t page) {
            com_ptr<ID2D1CommandList> commands;
            check_hresult(context->CreateCommandList(commands.put()));
            context->SetTarget(commands.get());
            context->BeginDraw();
            try {
                DrawPage(graphics_, content_, paper, page);
            } catch (...) {
                context->EndDraw();
                context->SetTarget(nullptr);
                throw;
            }
            const auto draw = context->EndDraw();
            context->SetTarget(nullptr);
            check_hresult(draw);
            check_hresult(commands->Close());
            check_hresult(print->AddPage(commands.get(), paper.size, nullptr));
        };
        const auto rangeOptions = options.try_as<Printing::IPrintTaskOptions2>();
        if (rangeOptions && rangeOptions.CustomPageRanges().Size()) {
            for (const auto& range : rangeOptions.CustomPageRanges()) {
                const auto first = std::max(1, range.FirstPageNumber());
                const auto last = std::min(paper.pages.pageCount, static_cast<std::size_t>(std::max(0, range.LastPageNumber())));
                for (std::size_t page = first; page <= last; ++page)
                    sendPage(page - 1);
            }
        } else {
            for (std::size_t page = 0; page < paper.pages.pageCount; ++page)
                sendPage(page);
        }
        return print->Close();
    } catch (...) {
        if (target)
            target->Cancel();
        return winrt::to_hresult();
    }

private:
    PrintContent content_;
    std::mutex mutex_;
    Graphics graphics_;
    com_ptr<IPrintPreviewDxgiPackageTarget> preview_;
    Paper paper_{};
};
}

bool ShowSystemPrint(HWND owner, PrintContent content) {
    struct Apartment {
        HRESULT result = RoInitialize(RO_INIT_SINGLETHREADED);
        ~Apartment() { if (SUCCEEDED(result)) RoUninitialize(); }
    };
    static thread_local const Apartment apartment;
    if (FAILED(apartment.result) && apartment.result != RPC_E_CHANGED_MODE)
        return false;
    try {
        const auto interop = winrt::get_activation_factory<Printing::PrintManager, IPrintManagerInterop>();
        Printing::PrintManager manager{nullptr};
        check_hresult(interop->GetForWindow(owner, winrt::guid_of<Printing::IPrintManager>(),
                                           winrt::put_abi(manager)));
        const auto title = winrt::hstring(content.title);
        const auto document = winrt::make_self<NativePrintSource>(std::move(content));
        const auto source = document.as<Printing::IPrintDocumentSource>();
        const auto token = manager.PrintTaskRequested([source, title, weak = document->get_weak()](const auto&, const auto& args) {
            const auto task = args.Request().CreatePrintTask(title, [source](const auto& request) {
                request.SetSource(source);
            });
            task.Completed([weak](const auto&, const auto&) {
                if (const auto document = weak.get())
                    document->ReleasePreview();
            });
            try {
                const auto pages = Printing::StandardPrintTaskOptions::CustomPageRanges();
                const auto displayed = task.Options().DisplayedOptions();
                UINT32 index{};
                if (!displayed.IndexOf(pages, index))
                    displayed.Append(pages);
            } catch (...) {
                // Older versions of Windows supply their own default list of print options.
            }
        });
        try {
            Foundation::IAsyncOperation<bool> operation{nullptr};
            check_hresult(interop->ShowPrintUIForWindowAsync(owner, winrt::guid_of<Foundation::IAsyncOperation<bool>>(),
                                                            winrt::put_abi(operation)));
            operation.Completed([manager, token](const auto&, auto) { manager.PrintTaskRequested(token); });
        } catch (...) {
            manager.PrintTaskRequested(token);
            throw;
        }
        return true;
    } catch (...) {
        return false;
    }
}
