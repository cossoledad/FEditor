#include "modern_explorer.h"

#include <appxpackaging.h>
#include <softpub.h>
#include <shlwapi.h>
#include <wintrust.h>
#include <wrl/client.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Management.Deployment.h>

#include <string>

namespace {
using namespace winrt;
using namespace winrt::Windows::Management::Deployment;
using Microsoft::WRL::ComPtr;
constexpr wchar_t feditorPackageName[] = L"Cossoledad.FEditor.ContextMenu";
constexpr wchar_t publisher[] = FEDITOR_MSIX_PUBLISHER;

winrt::Windows::Foundation::Uri FileUri(const std::filesystem::path& path) {
    const std::wstring source = path;
    std::wstring uri(source.size() * 3 + 16, L'\0');
    DWORD size = static_cast<DWORD>(uri.size());
    check_hresult(UrlCreateFromPathW(source.c_str(), uri.data(), &size, 0));
    return winrt::Windows::Foundation::Uri(uri.c_str());
}

ComPtr<IAppxManifestPackageId> ReadIdentity(const std::filesystem::path& path) {
    ComPtr<IStream> stream;
    check_hresult(SHCreateStreamOnFileEx(path.c_str(), STGM_READ | STGM_SHARE_DENY_WRITE, 0, FALSE, nullptr, &stream));
    ComPtr<IAppxFactory> factory;
    check_hresult(CoCreateInstance(__uuidof(AppxFactory), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)));
    ComPtr<IAppxPackageReader> reader;
    check_hresult(factory->CreatePackageReader(stream.Get(), &reader));
    ComPtr<IAppxManifestReader> manifest;
    check_hresult(reader->GetManifest(&manifest));
    ComPtr<IAppxManifestPackageId> identity;
    check_hresult(manifest->GetPackageId(&identity));
    return identity;
}

void VerifySignature(const std::filesystem::path& path) {
    WINTRUST_FILE_INFO file{sizeof(file), path.c_str()};
    WINTRUST_DATA data{sizeof(data)};
    data.dwUIChoice = WTD_UI_NONE;
    data.dwUnionChoice = WTD_CHOICE_FILE;
    data.pFile = &file;
    data.dwStateAction = WTD_STATEACTION_VERIFY;
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const auto noUi = reinterpret_cast<HWND>(INVALID_HANDLE_VALUE);
    const auto status = WinVerifyTrust(noUi, &action, &data);
    data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(noUi, &action, &data);
    if (status != ERROR_SUCCESS)
        throw_hresult(HRESULT_FROM_WIN32(status));
}
}

ModernExplorerResult SetModernExplorerMenu(bool enabled, const std::filesystem::path& directory) {
    constexpr auto unsupported = ModernExplorerResult{};
    const auto initialized = RoInitialize(RO_INIT_MULTITHREADED);
    if (FAILED(initialized))
        return {initialized, true};
    struct Apartment { ~Apartment() { RoUninitialize(); } } apartment;
    try {
        using winrt::Windows::Foundation::Metadata::ApiInformation;
        if (!ApiInformation::IsApiContractPresent(L"Windows.Foundation.UniversalApiContract", 14))
            return unsupported;
        const auto packageFile = directory / L"FEditor.ContextMenu.msix";
        std::uint64_t desired = 0;
        if (enabled) {
            if (!std::filesystem::is_regular_file(packageFile))
                return {HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND), true};
            const auto identity = ReadIdentity(packageFile);
            PWSTR name = nullptr;
            PWSTR subject = nullptr;
            const auto getName = identity->GetName(&name);
            const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> nameMemory(name, CoTaskMemFree);
            check_hresult(getName);
            const auto getPublisher = identity->GetPublisher(&subject);
            const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> subjectMemory(subject, CoTaskMemFree);
            check_hresult(getPublisher);
            if (std::wstring_view(name) != feditorPackageName || std::wstring_view(subject) != publisher)
                return {HRESULT_FROM_WIN32(ERROR_INVALID_DATA), true};
            check_hresult(identity->GetVersion(&desired));
            VerifySignature(packageFile);
        }

        PackageManager manager;
        for (const auto& package : manager.FindPackagesForUser(L"", feditorPackageName, publisher)) {
            if (enabled) {
                const auto version = package.Id().Version();
                const auto installed = (std::uint64_t(version.Major) << 48) |
                    (std::uint64_t(version.Minor) << 32) | (std::uint64_t(version.Build) << 16) | version.Revision;
                std::error_code error;
                if (std::filesystem::equivalent(package.EffectiveExternalPath().c_str(), directory, error)) {
                    if (installed >= desired)
                        return {S_OK, true};
                    continue;
                }
                if (installed > desired)
                    return {HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH), true};
            }
            const auto result = manager.RemovePackageAsync(package.Id().FullName()).get();
            check_hresult(result.ExtendedErrorCode());
        }
        if (enabled) {
            AddPackageOptions options;
            options.ExternalLocationUri(FileUri(directory));
            const auto result = manager.AddPackageByUriAsync(FileUri(packageFile), options).get();
            check_hresult(result.ExtendedErrorCode());
        }
        return {S_OK, true};
    } catch (const hresult_error& error) {
        return {error.code(), true};
    } catch (...) {
        return {E_FAIL, true};
    }
}
