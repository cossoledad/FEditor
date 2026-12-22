#pragma once

#include "text_io.h"

#include <condition_variable>
#include <future>
#include <mutex>

// The worker owns the file, codec and buffer. Only the owner thread reads
// Scintilla. A posted message carries no pointers and requests at most one
// block. Closing can drain the same requests without a nested message loop.
template<class Result>
class BackgroundWriter {
public:
    ~BackgroundWriter() {
        if (Running())
            Wait();
    }

    template<class Work>
    void Start(HWND owner, UINT message, Work work) {
        owner_ = owner;
        message_ = message;
        done_ = false;
        future_ = std::async(std::launch::async, [this, work = std::move(work)]() mutable {
            Result result{};
            try {
                result = work();
            } catch (...) {
                // Default result is a failed write.
            }
            {
                std::lock_guard lock(mutex_);
                done_ = true;
            }
            changed_.notify_one();
            PostMessageW(owner_, message_, 0, 0);
            return result;
        });
    }

    // Called by the worker. The referenced buffer lives until the UI responds.
    bool Read(const TextSource& source, std::size_t offset, std::span<char> buffer) {
        std::unique_lock lock(mutex_);
        if (!PostMessageW(owner_, message_, 0, 0))
            return false;
        pending_ = &source;
        offset_ = offset;
        buffer_ = buffer;
        changed_.notify_one();
        changed_.wait(lock, [&] { return !pending_; });
        return success_;
    }

    bool Running() const { return future_.valid(); }
    bool Poll(bool wait = false) {
        std::unique_lock lock(mutex_);
        if (wait)
            changed_.wait(lock, [&] { return pending_ || done_; });
        if (pending_) {
            const auto source = pending_;
            lock.unlock();
            bool success = false;
            try {
                success = source->read(offset_, buffer_);
            } catch (...) {}
            lock.lock();
            success_ = success;
            pending_ = nullptr;
            changed_.notify_one();
        }
        return done_;
    }

    Result Wait() {
        while (!Poll(true)) {}
        return future_.get();
    }

private:
    std::future<Result> future_;
    HWND owner_ = nullptr;
    UINT message_ = 0;
    std::mutex mutex_;
    std::condition_variable changed_;
    const TextSource* pending_ = nullptr;
    std::size_t offset_ = 0;
    std::span<char> buffer_;
    bool done_ = false, success_ = false;
};
