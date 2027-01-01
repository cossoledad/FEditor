#include "diagram_engine.h"
#include "diagram_channel.h"
#include "portable.h"

#include <algorithm>
#include <cstring>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>

namespace diagrams {
namespace {
struct Handle {
    HANDLE value{};
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

// Keep the WebView2 client DLL and its heaps out of the editing process.
// Anonymous handles are explicitly inherited by one copy of this executable.
class Host {
    std::optional<formatter::Scratch> temp_;
    Handle job_, process_, request_, response_, close_;
    Mapping frame_;
    std::stop_token shutdown_;

    bool DrainedBy(ULONGLONG deadline) const {
        for (;;) {
            JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
            if (!QueryInformationJobObject(job_.value, JobObjectBasicAccountingInformation, &info, sizeof(info), nullptr))
                return false;
            if (!info.ActiveProcesses)
                return true;
            if (GetTickCount64() >= deadline)
                return false;
            Sleep(10);
        }
    }
public:
    explicit Host(std::stop_token shutdown) : shutdown_(shutdown) {}
    ~Host() {
        if (!process_.value)
            return;
        // During controller startup a browser can already hold profile files,
        // before WebView2 can supply its PID. Drain the entire private job
        // before the caller releases the portable working directory.
        SetEvent(close_.value);
        const DWORD grace = shutdown_.stop_requested() ? 200 : 3500;
        const auto deadline = GetTickCount64() + grace;
        WaitForSingleObject(process_.value, grace);
        if (!DrainedBy(deadline)) {
            TerminateJobObject(job_.value, 1);
            DrainedBy(GetTickCount64() + 1000);
        }
    }
    bool Start(const formatter::Scratch* print = nullptr) {
        if (shutdown_.stop_requested())
            return false;
        job_.value = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!job_.value || !SetInformationJobObject(job_.value, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
            return false;
        SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
        Handle mapping{CreateFileMappingW(INVALID_HANDLE_VALUE, &attributes, PAGE_READWRITE, 0, sizeof(Frame), nullptr)};
        Handle parent{OpenProcess(SYNCHRONIZE, TRUE, GetCurrentProcessId())};
        request_.value = CreateEventW(&attributes, FALSE, FALSE, nullptr);
        response_.value = CreateEventW(&attributes, FALSE, FALSE, nullptr);
        close_.value = CreateEventW(&attributes, TRUE, FALSE, nullptr);
        frame_ = Map(mapping.value);
        if (!frame_ || !parent.value || !request_.value || !response_.value || !close_.value)
            return false;
        HANDLE handles[]{mapping.value, request_.value, response_.value, parent.value, close_.value};
        SIZE_T size{};
        InitializeProcThreadAttributeList(nullptr, 2, 0, &size);
        std::vector<BYTE> storage(size);
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 2, 0, &size))
            return false;
        struct Attributes {
            LPPROC_THREAD_ATTRIBUTE_LIST list;
            ~Attributes() { DeleteProcThreadAttributeList(list); }
        } guard{startup.lpAttributeList};
        if (!UpdateProcThreadAttribute(guard.list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles,
                                      sizeof(handles), nullptr, nullptr) ||
            !UpdateProcThreadAttribute(guard.list, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job_.value,
                                      sizeof(job_.value), nullptr, nullptr))
            return false;
        const auto exe = ExecutablePath();
        auto cmd = L"\"" + exe.native() + L"\" " + hostFlag;
        for (auto handle : handles) {
            if (handle != handles[0])
                cmd += L',';
            cmd += std::to_wstring(reinterpret_cast<std::uintptr_t>(handle));
        }
        const auto& directory = print ? *print : temp_.emplace();
        auto env = directory.Environment();
        PROCESS_INFORMATION child{};
        if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                            CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW,
                            env.data(), directory.path.c_str(), &startup.StartupInfo, &child))
            return false;
        CloseHandle(child.hThread);
        process_.value = child.hProcess;
        return true;
    }
    PrintStatus Print(PrintSize size) {
        frame_->type = 0;
        frame_->length = sizeof(size);
        std::memcpy(frame_->data, &size, sizeof(size));
        if (!SetEvent(request_.value))
            return PrintStatus::failed;
        std::stop_callback cancel(shutdown_, [this] { SetEvent(close_.value); });
        const HANDLE events[]{close_.value, response_.value, process_.value};
        if (WaitForMultipleObjects(3, events, FALSE, 120000) == WAIT_OBJECT_0 + 1)
            return static_cast<PrintStatus>(frame_->type);
        return PrintStatus::failed;
    }

    bool Render(Diagram& item, std::stop_token stop) {
        if (!Allowed(item.kind, item.source) || !Installed(item.kind)) {
            item.status = Status::invalid;
            return true;
        }
        frame_->type = static_cast<unsigned>(item.kind);
        frame_->length = static_cast<unsigned>(item.source.size());
        std::memcpy(frame_->data, item.source.data(), item.source.size());
        if (!SetEvent(request_.value))
            return false;
        const HANDLE events[]{response_.value, process_.value};
        const auto deadline = GetTickCount64() + 20000;
        while (!stop.stop_requested() && !shutdown_.stop_requested() && GetTickCount64() < deadline) {
            const auto result = WaitForMultipleObjects(2, events, FALSE, 35);
            if (result == WAIT_TIMEOUT)
                continue;
            if (result != WAIT_OBJECT_0 || frame_->length > sizeof(frame_->data))
                return false;
            item.status = Status::invalid;
            if (frame_->type == static_cast<unsigned>(Status::ready) && frame_->length) {
                item.png = std::make_shared<std::vector<unsigned char>>(frame_->data, frame_->data + frame_->length);
                item.status = Status::ready;
            }
            return true;
        }
        return false;
    }
};

struct Task {
    Batch batch;
    std::stop_token stop;
    std::promise<Batch> result;
    std::packaged_task<PrintStatus()> print;
};

class Worker {
    Handle wake_{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    std::mutex mutex_;
    std::deque<Task> tasks_;
    bool release_ = false;
    std::jthread thread_{[this](std::stop_token stop) {
        if (wake_.value)
            Run(stop);
    }};

    void Run(std::stop_token shutdown) {
        std::unique_ptr<Host> browser;
        ULONGLONG expires = 0;
        while (!shutdown.stop_requested()) {
            Task task;
            {
                std::lock_guard lock(mutex_);
                if (tasks_.empty()) {
                    if (shutdown.stop_requested())
                        break;
                    if (release_) {
                        expires = 0;
                        release_ = false;
                    }
                    ResetEvent(wake_.value);
                } else {
                    task = std::move(tasks_.front());
                    tasks_.pop_front();
                }
            }
            // Do not overlap two WebView2 trees. The printing thread waits
            // for this worker, never the UI thread.
            if (task.print.valid()) {
                browser.reset();
                task.print();
                continue;
            }
            if (task.batch.empty()) {
                const auto now = GetTickCount64();
                if (browser && now >= expires)
                    browser.reset();
                WaitForSingleObject(wake_.value, browser ? static_cast<DWORD>(expires - now) : INFINITE);
                continue;
            }
            try {
                std::size_t remaining = 2 * 1024 * 1024;
                for (const auto& item : task.batch)
                    if (item.png)
                        remaining -= std::min(remaining, item.png->size());
                for (auto& item : task.batch) {
                    if (task.stop.stop_requested() || shutdown.stop_requested())
                        break;
                    if (item.status != Status::pending)
                        continue;
                    if (!remaining) {
                        item.status = Status::limited;
                        continue;
                    }
                    if (!browser) {
                        browser = std::make_unique<Host>(shutdown);
                        if (!browser->Start())
                            throw std::runtime_error("Diagram runtime unavailable");
                    }
                    if (!browser->Render(item, task.stop))
                        throw std::runtime_error("Diagram rendering interrupted");
                    if (item.png && item.png->size() > remaining) {
                        item.png.reset();
                        item.status = Status::limited;
                    }
                    if (item.png)
                        remaining -= item.png->size();
                }
            } catch (...) {
                browser.reset();
                for (auto& item : task.batch)
                    if (item.status == Status::pending)
                        item.status = Status::unavailable;
            }
            expires = GetTickCount64() + 6000;
            task.result.set_value(std::move(task.batch));
        }
    }
public:
    ~Worker() {
        std::lock_guard lock(mutex_);
        thread_.request_stop();
        SetEvent(wake_.value);
    }

    void ReleaseIdle() {
        std::lock_guard lock(mutex_);
        release_ = true;
        SetEvent(wake_.value);
    }

    PrintStatus Print(const formatter::Scratch& scratch, PrintSize size, std::stop_token stop) {
        if (!wake_.value || stop.stop_requested())
            return PrintStatus::unavailable;
        Task task;
        task.stop = stop;
        task.print = std::packaged_task<PrintStatus()>([&scratch, size, stop] {
            if (stop.stop_requested())
                return PrintStatus::failed;
            Host host(stop);
            return host.Start(&scratch) ? host.Print(size) : PrintStatus::unavailable;
        });
        auto result = task.print.get_future();
        {
            std::lock_guard lock(mutex_);
            tasks_.push_front(std::move(task));
            SetEvent(wake_.value);
        }
        // A queued export can be cancelled without waiting for a slow
        // preview. Once dequeued, only the worker can complete the promise.
        std::stop_callback cancel(stop, [&] {
            std::lock_guard lock(mutex_);
            for (auto it = tasks_.begin(); it != tasks_.end();) {
                if (it->print.valid() && it->stop == stop) {
                    it->print(); // observes the stop before starting a host
                    it = tasks_.erase(it);
                } else {
                    ++it;
                }
            }
        });
        return result.get(); // keeps scratch alive until the job has drained
    }

    std::future<Batch> Queue(Batch batch, std::stop_token stop) {
        std::lock_guard lock(mutex_);
        if (!wake_.value || batch.empty() || batch.size() > 12)
            throw std::runtime_error("Invalid diagram task");
        release_ = false;
        std::erase_if(tasks_, [](const Task& t) { return !t.print.valid() && t.stop.stop_requested(); });
        tasks_.push_back({std::move(batch), stop});
        SetEvent(wake_.value);
        return tasks_.back().result.get_future();
    }
};
}

Kind Language(std::string_view token) {
    if (token.size() > 16)
        return Kind::none;
    std::string name(token);
    for (char& c : name)
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
    if (name == "mermaid" || name == "mmd") return Kind::mermaid;
    if (name == "plantuml" || name == "puml") return Kind::plantuml;
    if (name == "dot" || name == "graphviz") return Kind::dot;
    return Kind::none;
}

bool Allowed(Kind kind, std::string_view text) {
    if (kind == Kind::none || text.empty() || text.size() > 32 * 1024 || text.find('\0') != text.npos)
        return false;
    text.remove_prefix(std::min(text.size(), text.find_first_not_of(" \t\r\n")));
    if (text.empty())
        return false;
    if (kind == Kind::plantuml && text.find('!') != text.npos) {
        for (std::string_view rest = text; !rest.empty();) {
            const auto first = rest.find_first_not_of(" \t\r\n");
            if (first == rest.npos) break;
            if (rest[first] == '!')
                return false;
            rest.remove_prefix(first);
            rest.remove_prefix(std::min(rest.size(), rest.find_first_of("\r\n")));
        }
    }
    return kind != Kind::mermaid || (text.find("%%{") == text.npos && !text.starts_with("---"));
}

static Worker& Service() {
    static Worker worker;
    return worker;
}

PrintStatus PrintHtml(const formatter::Scratch& scratch, unsigned width, unsigned height, std::stop_token stop) {
    return Service().Print(scratch, {width, height}, stop);
}

void ReleaseIdle() { Service().ReleaseIdle(); }

std::future<Batch> Submit(Batch batch, std::stop_token stop) {
    return Service().Queue(std::move(batch), stop);
}
}
