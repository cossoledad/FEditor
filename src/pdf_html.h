#pragma once

#include "markdown_pdf.h"

PdfResult WritePagedPdf(const std::filesystem::path& destination, const TextSource& source,
                        const MarkdownStyle& style, const PdfLayout& layout, std::stop_token stop);
