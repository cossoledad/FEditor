#include <windows.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <cstdio>
#include <memory>
#include <string_view>

namespace {
constexpr CLSID commandId{0xd7a6069c, 0xe72e, 0x4e73, {0x8d, 0x1d, 0x52, 0x04, 0xda, 0x54, 0x19, 0x12}};

bool Test(HMODULE module) {
    using Microsoft::WRL::ComPtr;
    using ClassObject = decltype(&DllGetClassObject);
    using CanUnload = decltype(&DllCanUnloadNow);
    const auto getFactory = reinterpret_cast<ClassObject>(GetProcAddress(module, "DllGetClassObject"));
    const auto canUnload = reinterpret_cast<CanUnload>(GetProcAddress(module, "DllCanUnloadNow"));
    if (!getFactory || !canUnload || canUnload() != S_OK)
        return false;
    ComPtr<IClassFactory> factory;
    if (getFactory(GUID_NULL, IID_PPV_ARGS(&factory)) != CLASS_E_CLASSNOTAVAILABLE ||
        FAILED(getFactory(commandId, IID_PPV_ARGS(&factory))))
        return false;
    ComPtr<IExplorerCommand> command;
    if (FAILED(factory->CreateInstance(nullptr, IID_PPV_ARGS(&command))) || canUnload() != S_FALSE)
        return false;
    CLSID canonical{};
    EXPCMDSTATE state{};
    PWSTR icon = nullptr;
    const auto iconResult = command->GetIcon(nullptr, &icon);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> iconMemory(icon, CoTaskMemFree);
    if (FAILED(iconResult) || !icon || !std::wstring_view(icon).ends_with(L"FEditorShell.dll,-101") ||
        FAILED(command->GetCanonicalName(&canonical)) || canonical != commandId ||
        FAILED(command->GetState(nullptr, FALSE, &state)) || state != ECS_ENABLED ||
        command->Invoke(nullptr, nullptr) != E_INVALIDARG)
        return false;
    command.Reset();
    factory.Reset();
    return canUnload() == S_OK;
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 2)
        return 2;
    const auto module = LoadLibraryExW(argv[1], nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    const bool success = module && Test(module);
    if (module)
        FreeLibrary(module);
    if (!success)
        std::fputs("Could not load or exercise the FEditor Explorer COM command.\n", stderr);
    return success ? 0 : 1;
}
