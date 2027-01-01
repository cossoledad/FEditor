#pragma once

#include "formatter_tools.h"
#include <functional>

namespace components {
using formatter::Result;

struct Version {
    std::string number;
    std::wstring label;
};

struct Component {
    const wchar_t* title;
    Version installed, available;
    unsigned bytes{};
    Result checked = Result::busy;
    std::function<void(Component&)> refresh;
    std::function<Result(Component&, std::stop_token)> check;
    std::function<Result(std::atomic<unsigned>&, std::stop_token)> install;
    std::function<Result()> remove;

    bool pinned = false;
    bool runtime = false;

    bool Bundled() const { return !install; }
    bool CanUpdate() const;
};

// Construct on demand. Opening the catalog never checks remote sources.
std::vector<Component> Catalog();
std::vector<Component*> Pending(std::vector<Component>& entries);
}
