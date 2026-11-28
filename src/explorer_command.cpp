#include <windows.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <wrl/implements.h>
#include <wrl/module.h>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {
using namespace Microsoft::WRL;
constexpr CLSID commandId{0xd7a6069c, 0xe72e, 0x4e73, {0x8d, 0x1d, 0x52, 0x04, 0xda, 0x54, 0x19, 0x12}};
HMODULE module = nullptr;

std::filesystem::path ModulePath() {
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size())
        return {};
    path.resize(length);
    return path;
}

class ExplorerCommand final : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IExplorerCommand> {
public:
    IFACEMETHODIMP GetTitle(IShellItemArray*, PWSTR* title) override {
        return SHStrDupW(PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE ?
                         L"用 FEditor 打开" : L"Open with FEditor", title);
    }
    IFACEMETHODIMP GetIcon(IShellItemArray*, PWSTR* icon) override {
        try {
            const auto path = ModulePath();
            return path.empty() ? E_FAIL : SHStrDupW((path.wstring() + L",-101").c_str(), icon);
        } catch (...) { return E_OUTOFMEMORY; }
    }
    IFACEMETHODIMP GetToolTip(IShellItemArray*, PWSTR* tip) override { *tip = nullptr; return E_NOTIMPL; }
    IFACEMETHODIMP GetCanonicalName(GUID* name) override { *name = commandId; return S_OK; }
    IFACEMETHODIMP GetFlags(EXPCMDFLAGS* flags) override { *flags = ECF_DEFAULT; return S_OK; }
    IFACEMETHODIMP EnumSubCommands(IEnumExplorerCommand** commands) override { *commands = nullptr; return E_NOTIMPL; }
    IFACEMETHODIMP GetState(IShellItemArray*, BOOL, EXPCMDSTATE* state) override {
        *state = ECS_ENABLED;
        return S_OK;
    }

    IFACEMETHODIMP Invoke(IShellItemArray* items, IBindCtx*) override {
        if (!items)
            return E_INVALIDARG;
        try {
            const auto root = ModulePath().parent_path();
            if (root.empty())
                return E_FAIL;
            const auto executable = root / L"FEditor.exe";
            std::vector<std::wstring> arguments;
            DWORD count = 0;
            HRESULT result = items->GetCount(&count);
            if (FAILED(result))
                return result;
            for (DWORD i = 0; i < count; ++i) {
                ComPtr<IShellItem> item;
                PWSTR path = nullptr;
                if (SUCCEEDED(items->GetItemAt(i, &item)) &&
                    SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> file(path, CoTaskMemFree);
                    arguments.emplace_back(L"\"" + std::wstring(file.get()) + L"\"");
                }
            }
            if (arguments.empty())
                return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

            const std::wstring program = L"\"" + executable.wstring() + L"\"";
            const auto launch = [&](std::wstring& command) {
                STARTUPINFOW startup{sizeof(startup)};
                PROCESS_INFORMATION process{};
                if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
                                    nullptr, root.c_str(), &startup, &process))
                    return HRESULT_FROM_WIN32(GetLastError());
                CloseHandle(process.hThread);
                CloseHandle(process.hProcess);
                return S_OK;
            };
            std::wstring command = program;
            for (const auto& argument : arguments) {
                if (command.size() + argument.size() + 2 >= 32767) {
                    if (command.size() == program.size())
                        return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
                    if (FAILED(result = launch(command)))
                        return result;
                    command = program;
                }
                command += L' ';
                command += argument;
            }
            return launch(command);
        } catch (...) { return E_OUTOFMEMORY; }
    }
};

class CommandFactory final : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IClassFactory> {
public:
    IFACEMETHODIMP CreateInstance(IUnknown* outer, REFIID iid, void** object) override {
        *object = nullptr;
        if (outer)
            return CLASS_E_NOAGGREGATION;
        const auto command = Make<ExplorerCommand>();
        return command ? command.CopyTo(iid, object) : E_OUTOFMEMORY;
    }
    IFACEMETHODIMP LockServer(BOOL lock) override {
        auto& lifetime = Module<InProc>::GetModule();
        if (lock)
            lifetime.IncrementObjectCount();
        else
            lifetime.DecrementObjectCount();
        return S_OK;
    }
};
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH)
        module = instance;
    return TRUE;
}

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void** object) {
    *object = nullptr;
    if (clsid != commandId)
        return CLASS_E_CLASSNOTAVAILABLE;
    Module<InProc>::GetModule();
    const auto factory = Make<CommandFactory>();
    return factory ? factory.CopyTo(iid, object) : E_OUTOFMEMORY;
}

HRESULT WINAPI DllCanUnloadNow() { return Module<InProc>::GetModule().GetObjectCount() ? S_FALSE : S_OK; }
