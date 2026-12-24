#pragma once

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>

// Stage source-relative edits before mutating the document. Dense runs share a
// record, sparse runs never copy the intervening text. Replay in source order.
class ReplacementPlan {
public:
    using Offset = std::int64_t;
    static constexpr Offset maxGap = 8;
    void Add(Offset begin, Offset end, std::string_view gap, std::string_view replacement);
    void Prepare();
    bool Next(Offset& begin, Offset& end, std::string& replacement);

private:
    struct Record { Offset begin, end; std::size_t size; };
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file_{nullptr, std::fclose};
    std::string memory_, pending_;
    Offset start_ = -1, end_ = 0;
    std::size_t cursor_ = 0, count_ = 0;
    void Flush();
    void Write(const void* data, std::size_t size);
    void Read(void* data, std::size_t size);
};
