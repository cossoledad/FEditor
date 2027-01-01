#include "component_dialog.h"
#include "component_manager.h"
#include "localization.h"

#include <commctrl.h>
#include <format>
#include <thread>
#include <vector>

namespace {
using namespace components;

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
    dialog.pszWindowTitle = Tr(L"Components");
    dialog.pszMainInstruction = title;
    dialog.pszContent = Tr(L"Working…");
    dialog.pfCallback = Progress;
    dialog.lpCallbackData = reinterpret_cast<LONG_PTR>(&job);
    job.worker = std::jthread([&](std::stop_token stop) {
        try {
            job.result = work(job.received, stop);
        } catch (const std::exception&) {
            job.result = Result::storage;
        }
    });
    const auto status = TaskDialogIndirect(&dialog, nullptr, nullptr, nullptr);
    job.worker.request_stop();
    job.worker.join();
    return FAILED(status) ? Result::storage : job.result.load();
} catch (const std::exception&) {
    return Result::storage;
}

enum { check = 90, apply, removeTool, updateAll, first = 100 };

int Choose(HWND owner, const wchar_t* title, const wchar_t* text,
           const std::vector<TASKDIALOG_BUTTON>& buttons, bool main, const wchar_t* included = nullptr) {
    TASKDIALOGCONFIG dialog{sizeof(dialog)};
    dialog.hwndParent = owner;
    dialog.dwFlags = TDF_USE_COMMAND_LINKS | TDF_POSITION_RELATIVE_TO_WINDOW | TDF_ALLOW_DIALOG_CANCELLATION;
    dialog.dwCommonButtons = main ? TDCBF_CLOSE_BUTTON : TDCBF_CANCEL_BUTTON;
    dialog.pszWindowTitle = L"FEditor";
    dialog.pszMainInstruction = title;
    dialog.pszContent = text;
    dialog.pszFooter = included;
    if (main)
        dialog.cxWidth = 285;
    dialog.cButtons = static_cast<UINT>(buttons.size());
    dialog.pButtons = buttons.data();
    dialog.nDefaultButton = main ? IDCLOSE : IDCANCEL;
    int choice = 0;
    return FAILED(TaskDialogIndirect(&dialog, &choice, nullptr, nullptr)) ? IDCANCEL : choice;
}

std::wstring Target(const Component& entry) {
    auto text = entry.available.label;
    if (entry.bytes)
        text += std::format(L" · {:.1f} MiB", entry.bytes / 1048576.0);
    return text;
}

std::wstring Status(const Component& entry) {
    if (entry.installed.number == "?")
        return Tr(L"Unrecognized installation");
    auto status = entry.installed.number.empty() ? std::wstring(Tr(L"Download")) + L" " + Target(entry) :
        TrFormat(L"Installed: {}", entry.installed.label);
    if (entry.CanUpdate())
        status += L" → " + entry.available.label;
    else if (entry.checked == Result::complete && !entry.installed.number.empty())
        status += std::wstring(L" · ") + (entry.pinned ? Tr(L"Verified") : Tr(L"Up to date"));
    if (entry.checked != Result::complete && entry.checked != Result::busy)
        status += std::wstring(L" · ") + Tr(L"Check failed");
    return status;
}

int Action(HWND owner, const Component& entry) {
    if (entry.installed.number.empty()) {
        if (entry.runtime &&
            MessageBoxW(owner, Tr(L"Use the system WebView2 if available. Download a portable copy (417 MiB)?"),
                        entry.title, MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) != IDYES)
            return IDCANCEL;
        return apply;
    }
    if (entry.installed.number == "?") {
        MessageBoxW(owner, Tr(L"Unrecognized files. Manage them manually in FEditorData\\Tools."),
                    entry.title, MB_OK | MB_ICONINFORMATION);
        return IDCANCEL;
    }
    std::vector<TASKDIALOG_BUTTON> buttons{{check, entry.pinned ? Tr(L"Verify component") : Tr(L"Check for updates")}};
    const auto action = std::wstring(entry.CanUpdate() ? Tr(L"Update") : Tr(L"Download again")) + L" " + Target(entry);
    if (!formatter::Newer(entry.installed.number, entry.available.number))
        buttons.push_back({apply, action.c_str()});
    buttons.push_back({removeTool, Tr(L"Uninstall")});
    return Choose(owner, entry.title, Status(entry).c_str(), buttons, false);
}

Result DownloadOne(HWND owner, Component& entry) {
    const auto result = RunTask(owner, entry.title, entry.bytes, entry.install);
    entry.refresh(entry);
    return result;
}
}

void ShowComponents(HWND owner) {
    auto entries = Catalog();
    std::wstring included = Tr(L"Included with FEditor");
    std::vector<Component*> optional;
    for (auto& entry : entries) {
        if (entry.Bundled())
            included += std::wstring(L" · ") + entry.title + L" " + entry.installed.label;
        else
            optional.push_back(&entry);
    }
    for (;;) {
        const auto pending = Pending(entries);
        std::vector<std::wstring> labels;
        std::vector<TASKDIALOG_BUTTON> buttons;
        for (const auto* entry : optional)
            labels.push_back(std::wstring(entry->title) + L"\n" + Status(*entry));
        for (const auto& label : labels)
            buttons.push_back({first + static_cast<int>(buttons.size()), label.c_str()});
        buttons.push_back({check, Tr(L"Check for updates")});
        if (!pending.empty())
            buttons.push_back({updateAll, Tr(L"Update installed components")});
        const int choice = Choose(owner, Tr(L"Components"),
            Tr(L"Download to FEditorData\\Tools. No PATH changes."), buttons, true, included.c_str());
        const bool single = choice >= first && choice < first + static_cast<int>(optional.size());
        if (!single && choice != check && choice != updateAll)
            return;
        auto* selected = single ? optional[choice - first] : nullptr;
        const int action = selected ? Action(owner, *selected) : choice;
        Result result = Result::cancelled;
        if (action == check) {
            result = RunTask(owner, Tr(L"Checking for updates…"), 0, [&](auto&, std::stop_token stop) {
                for (auto* entry : optional) {
                    if (selected && entry != selected)
                        continue;
                    if (entry->check(*entry, stop) == Result::cancelled)
                        return Result::cancelled;
                }
                return Result::complete;
            });
        } else if (action == updateAll) {
            std::wstring summary = Tr(L"Update these components?");
            for (auto* entry : pending)
                summary += std::wstring(L"\n") + entry->title + L"  " + Target(*entry);
            if (MessageBoxW(owner, summary.c_str(), Tr(L"Components"),
                            MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDYES) {
                for (auto* entry : pending) {
                    result = DownloadOne(owner, *entry);
                    if (result != Result::complete)
                        break;
                }
            }
        } else if (action == apply) {
            result = DownloadOne(owner, *selected);
        } else if (action == removeTool) {
            if (MessageBoxW(owner, TrFormat(L"Uninstall {}?", selected->title).c_str(),
                            Tr(L"Components"), MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDYES) {
                result = RunTask(owner, selected->title, 0, [&](auto&, std::stop_token stop) {
                    return stop.stop_requested() ? Result::cancelled : selected->remove();
                });
                selected->refresh(*selected);
            }
        }
        if (result != Result::complete && result != Result::cancelled)
            MessageBoxW(owner, ErrorMessage(result), Tr(L"Components"), MB_OK | MB_ICONERROR);
    }
}
