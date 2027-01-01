#pragma once

#include "diagram_components.h"
#include <future>
#include <memory>

namespace diagrams {
using Image = std::shared_ptr<const std::vector<unsigned char>>;
enum class Status { pending, ready, missing, invalid, unavailable, limited };
struct Diagram {
    Kind kind{};
    std::string source;
    Status status = Status::pending;
    Image png;
};
using Batch = std::vector<Diagram>;
Kind Language(std::string_view token);
enum class PrintStatus { failed, complete, fallback, unavailable };
PrintStatus PrintHtml(const formatter::Scratch& scratch, unsigned width, unsigned height, std::stop_token stop);
bool Allowed(Kind kind, std::string_view source);
void ReleaseIdle();
std::future<Batch> Submit(Batch batch, std::stop_token stop);
}
