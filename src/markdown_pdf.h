#pragma once

#include "markdown_render.h"
#include "pdf_layout.h"
#include "text_io.h"
#include <functional>

enum class PdfResult { failed, unavailable, tooLarge, cancelled, written, basic, withFallback, runtime };

PdfResult StreamMarkdownSections(const TextSource& source, std::stop_token stop,
                                 const std::function<PdfResult(std::string_view)>& consume);
PdfResult WriteMarkdownPdf(const std::filesystem::path& destination, const TextSource& source,
                           MarkdownStyle style, std::stop_token stop = {}, const PdfLayout& layout = {});
void ExportMarkdownPdf(HWND owner, std::filesystem::path suggestion, const TextSource& source,
                       MarkdownStyle style);
