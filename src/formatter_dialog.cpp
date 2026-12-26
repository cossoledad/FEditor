#include "formatter_dialog.h"
#include "formatter_tools.h"
#include "localization.h"

#include <commctrl.h>
#include <thread>
#include <vector>

namespace {
using namespace formatter;

struct Download {
    std::atomic<unsigned> received{};
    std::atomic<Result> result{Result::busy};
    unsigned total{};
    bool verifying = false;
    std::jthread worker;
};

HRESULT CALLBACK Progress(HWND dialog, UINT event, WPARAM, LPARAM, LONG_PTR data) {
    auto& job = *reinterpret_cast<Download*>(data);
    if (event == TDN_CREATED) {
        if (!job.total)
            SendMessageW(dialog, TDM_SET_PROGRESS_BAR_MARQUEE, TRUE, 30);
        else
            SendMessageW(dialog, TDM_SET_PROGRESS_BAR_RANGE, 0, MAKELPARAM(0, 100));
    } else if (event == TDN_TIMER) {
        if (job.result != Result::busy) {
            SendMessageW(dialog, TDM_CLICK_BUTTON, IDCANCEL, 0);
        } else if (job.total) {
            const auto bytes = job.received.load();
            const auto percent = 100ULL * bytes / job.total;
            SendMessageW(dialog, TDM_SET_PROGRESS_BAR_POS, percent, 0);
            if (!job.verifying && bytes == job.total) {
                job.verifying = true;
                SendMessageW(dialog, TDM_SET_ELEMENT_TEXT, TDE_CONTENT,
                             reinterpret_cast<LPARAM>(Tr(L"Verifying and extracting…")));
            }
        }
    } else if (event == TDN_BUTTON_CLICKED) {
        job.worker.request_stop();
    }
    return S_OK;
}

const wchar_t* ErrorMessage(Result result) {
    switch (result) {
    case Result::download: return Tr(L"Download failed. Check your connection and try again.");
    case Result::checksum: return Tr(L"SHA-256 mismatch. Download discarded.");
    case Result::unpack: return Tr(L"Extraction failed. Check available disk space.");
    case Result::systemTools: return Tr(L"Windows curl.exe or tar.exe is unavailable.");
    default: return Tr(L"Cannot write to FEditorData\\Tools. Check permissions and disk space.");
    }
}

template<typename Work>
Result RunTask(HWND owner, const wchar_t* title, unsigned total, Work work) try {
    Download job;
    job.total = total;
    TASKDIALOGCONFIG dialog{sizeof(dialog)};
    dialog.hwndParent = owner;
    dialog.dwFlags = (total ? TDF_SHOW_PROGRESS_BAR : TDF_SHOW_MARQUEE_PROGRESS_BAR) | TDF_CALLBACK_TIMER | TDF_POSITION_RELATIVE_TO_WINDOW |
                     TDF_ALLOW_DIALOG_CANCELLATION;
    dialog.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    dialog.pszWindowTitle = Tr(L"Formatting tools");
    dialog.pszMainInstruction = title;
    dialog.pszContent = Tr(L"Working…");
    dialog.pfCallback = Progress;
    dialog.lpCallbackData = reinterpret_cast<LONG_PTR>(&job);
    job.worker = std::jthread([&](std::stop_token stop) {
        job.result = work(job.received, stop);
    });
    const auto status = TaskDialogIndirect(&dialog, nullptr, nullptr, nullptr);
    job.worker.request_stop();
    job.worker.join();
    return FAILED(status) ? Result::storage : job.result.load();
} catch (const std::exception&) {
    return Result::storage;
}

std::wstring VersionLabel(const std::string& version, const std::string& component) {
    const std::wstring number(version.begin(), version.end());
    return component.empty() ? number :
        std::wstring(component.begin(), component.end()) + L" (Rust " + number + L")";
}

enum { check = 90, apply, removeTool, first = 100 };

int Choose(HWND owner, const wchar_t* title, const wchar_t* text,
           const std::vector<TASKDIALOG_BUTTON>& buttons, bool main) {
    TASKDIALOGCONFIG dialog{sizeof(dialog)};
    dialog.hwndParent = owner;
    dialog.dwFlags = TDF_USE_COMMAND_LINKS | TDF_POSITION_RELATIVE_TO_WINDOW | TDF_ALLOW_DIALOG_CANCELLATION;
    dialog.dwCommonButtons = main ? TDCBF_CLOSE_BUTTON : TDCBF_CANCEL_BUTTON;
    dialog.pszWindowTitle = L"FEditor";
    dialog.pszMainInstruction = title;
    dialog.pszContent = text;
    dialog.cButtons = static_cast<UINT>(buttons.size());
    dialog.pButtons = buttons.data();
    dialog.nDefaultButton = main ? IDCLOSE : IDCANCEL;
    int choice = 0;
    return FAILED(TaskDialogIndirect(&dialog, &choice, nullptr, nullptr)) ? IDCANCEL : choice;
}

struct Entry {
    Tool tool;
    std::string installed;
    std::string component;
    Result checked = Result::busy;

    std::wstring Target() const {
        auto text = VersionLabel(tool.version, tool.component);
        if (tool.DownloadBytes())
            text += std::format(L" · {:.1f} MiB", tool.DownloadBytes() / 1048576.0);
        return text;
    }

    std::wstring Status() const {
        if (installed == "?")
            return Tr(L"Unrecognized installation");
        auto status = installed.empty() ? std::wstring(Tr(L"Download")) + L" " + Target() :
            TrFormat(L"Installed: {}", VersionLabel(installed, component));
        if (!installed.empty() && Newer(tool.version, installed))
            status += L" → " + VersionLabel(tool.version, tool.component);
        else if (checked == Result::complete && !installed.empty())
            status += std::wstring(L" · ") + Tr(L"Up to date");
        if (checked != Result::complete && checked != Result::busy)
            status += std::wstring(L" · ") + Tr(L"Check failed");
        return status;
    }

    int Action(HWND owner) const {
        if (installed.empty())
            return apply;
        if (installed == "?") {
            MessageBoxW(owner, Tr(L"Unrecognized files. Manage them manually in FEditorData\\Tools."),
                        tool.title, MB_OK | MB_ICONINFORMATION);
            return IDCANCEL;
        }
        std::vector<TASKDIALOG_BUTTON> buttons{{check, Tr(L"Check for updates")}};
        const auto action = std::wstring(Newer(tool.version, installed) ? Tr(L"Update") : Tr(L"Download again")) +
                            L" " + Target();
        if (!Newer(installed, tool.version))
            buttons.push_back({apply, action.c_str()});
        buttons.push_back({removeTool, Tr(L"Uninstall")});
        return Choose(owner, tool.title, Status().c_str(), buttons, false);
    }
};
}

void ShowFormattingTools(HWND owner) {
    std::vector<Entry> entries;
    for (const auto& tool : Tools()) {
        auto& entry = entries.emplace_back(Entry{tool});
        entry.installed = InstalledVersion(tool, &entry.component);
    }

    for (;;) {
        std::vector<std::wstring> labels;
        std::vector<TASKDIALOG_BUTTON> buttons;
        for (const auto& entry : entries)
            labels.push_back(std::wstring(entry.tool.title) + L"\n" + entry.Status());
        for (const auto& label : labels)
            buttons.push_back({first + static_cast<int>(buttons.size()), label.c_str()});
        buttons.push_back({check, Tr(L"Check for updates")});
        const int choice = Choose(owner, Tr(L"Formatting tools"),
            Tr(L"Download to FEditorData\\Tools. No PATH changes."), buttons, true);
        if (choice != check && (choice < first || choice >= first + static_cast<int>(entries.size())))
            return;
        auto* selected = choice == check ? nullptr : &entries[choice - first];
        const int action = selected ? selected->Action(owner) : check;
        Result result = Result::cancelled;
        if (action == check) {
            result = RunTask(owner, Tr(L"Checking for updates…"), 0, [&](auto&, std::stop_token stop) {
                for (auto& entry : entries) {
                    if (selected && &entry != selected)
                        continue;
                    const auto status = CheckLatest(entry.tool, stop);
                    if (status == Result::cancelled)
                        return status;
                    entry.checked = status;
                }
                return Result::complete;
            });
        } else if (action == apply) {
            result = RunTask(owner, selected->tool.title, selected->tool.DownloadBytes(),
                [&](auto& progress, std::stop_token stop) { return Install(selected->tool, progress, stop); });
        } else if (action == removeTool) {
            if (MessageBoxW(owner, TrFormat(L"Uninstall {}?", selected->tool.title).c_str(),
                            Tr(L"Formatting tools"), MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDYES)
                result = Uninstall(selected->tool);
        }
        if (result != Result::complete && result != Result::cancelled)
            MessageBoxW(owner, ErrorMessage(result), Tr(L"Formatting tools"), MB_OK | MB_ICONERROR);
        if (selected)
            selected->installed = InstalledVersion(selected->tool, &selected->component);
    }
}
