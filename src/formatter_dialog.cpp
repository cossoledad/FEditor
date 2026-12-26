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
        SendMessageW(dialog, TDM_SET_PROGRESS_BAR_RANGE, 0, MAKELPARAM(0, 100));
    } else if (event == TDN_TIMER) {
        if (job.result != Result::busy) {
            SendMessageW(dialog, TDM_CLICK_BUTTON, IDCANCEL, 0);
        } else {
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

Result DownloadTool(HWND owner, const Tool& tool) try {
    Download job;
    job.total = tool.DownloadBytes();
    TASKDIALOGCONFIG dialog{sizeof(dialog)};
    dialog.hwndParent = owner;
    dialog.dwFlags = TDF_SHOW_PROGRESS_BAR | TDF_CALLBACK_TIMER | TDF_POSITION_RELATIVE_TO_WINDOW |
                     TDF_ALLOW_DIALOG_CANCELLATION;
    dialog.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    dialog.pszWindowTitle = Tr(L"Formatting tools");
    dialog.pszMainInstruction = tool.title;
    dialog.pszContent = Tr(L"Downloading…");
    dialog.pfCallback = Progress;
    dialog.lpCallbackData = reinterpret_cast<LONG_PTR>(&job);
    job.worker = std::jthread([&](std::stop_token stop) {
        job.result = Install(tool, job.received, stop);
    });
    const auto status = TaskDialogIndirect(&dialog, nullptr, nullptr, nullptr);
    job.worker.request_stop();
    job.worker.join();
    return FAILED(status) ? Result::storage : job.result.load();
} catch (const std::exception&) {
    return Result::storage;
}
}

void ShowFormattingTools(HWND owner) {
    constexpr int first = 100;
    for (;;) {
        std::vector<std::wstring> labels;
        std::vector<TASKDIALOG_BUTTON> buttons;
        for (const auto& tool : Tools()) {
            const auto action = tool.Installed().empty() ? Tr(L"Download") : Tr(L"Installed · Download again");
            labels.push_back(std::format(L"{}\n{} · {:.1f} MiB", tool.title, action,
                                         tool.DownloadBytes() / 1048576.0));
        }
        for (const auto& label : labels)
            buttons.push_back({first + static_cast<int>(buttons.size()), label.c_str()});

        TASKDIALOGCONFIG dialog{sizeof(dialog)};
        dialog.hwndParent = owner;
        dialog.dwFlags = TDF_USE_COMMAND_LINKS | TDF_POSITION_RELATIVE_TO_WINDOW | TDF_ALLOW_DIALOG_CANCELLATION;
        dialog.dwCommonButtons = TDCBF_CLOSE_BUTTON;
        dialog.pszWindowTitle = L"FEditor";
        dialog.pszMainInstruction = Tr(L"Formatting tools");
        dialog.pszContent = Tr(L"Download to FEditorData\\Tools. No PATH changes.");
        dialog.cButtons = static_cast<UINT>(buttons.size());
        dialog.pButtons = buttons.data();
        dialog.nDefaultButton = IDCLOSE;
        int choice = 0;
        if (FAILED(TaskDialogIndirect(&dialog, &choice, nullptr, nullptr)) ||
            choice < first || choice >= first + static_cast<int>(buttons.size()))
            return;
        const auto result = DownloadTool(owner, Tools()[choice - first]);
        if (result != Result::complete && result != Result::cancelled)
            MessageBoxW(owner, ErrorMessage(result), Tr(L"Formatting tools"), MB_OK | MB_ICONERROR);
    }
}
