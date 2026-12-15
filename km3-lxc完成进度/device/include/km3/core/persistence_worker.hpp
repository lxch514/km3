#pragma once
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
namespace km3::core {
// Non-RT only. Capacity includes queued, running AND completed callbacks, so a
// hung disk or a stalled network owner cannot produce unbounded hidden backlog.
class PersistenceWorker {
public:
    using Completion = std::function<void()>;
    using Work = std::function<Completion()>;
    static constexpr size_t kJobs = 128, kBytes = 2 * 1024 * 1024;
    PersistenceWorker() : thread_([this] { Run(); }) {}
    ~PersistenceWorker() { Stop(); }
    bool Submit(size_t bytes, Work work) {
        std::unique_lock<std::mutex> lock(mutex_);
        if (stopping_ || jobs_ >= kJobs || bytes > kBytes - bytes_)
            return false;
        ++jobs_;
        bytes_ += bytes;
        queued_.push_back({bytes, std::move(work), {}});
        cv_.notify_one();
        return true;
    }
    void Drain() {
        for (size_t n = 0; n < kJobs; ++n) {
            Item item;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (done_.empty())
                    break;
                item = std::move(done_.front());
                done_.pop_front();
                --jobs_;
                bytes_ -= item.bytes;
            }
            if (item.completion)
                item.completion();
        }
    }
    bool Failed() const { return failed_.load(); }
    void Stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
            cv_.notify_one();
        }
        if (thread_.joinable())
            thread_.join();
    }

private:
    struct Item {
        size_t bytes = 0;
        Work work;
        Completion completion;
    };
    void Run() {
        for (;;) {
            Item item;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [this] { return stopping_ || !queued_.empty(); });
                if (stopping_)
                    return;
                item = std::move(queued_.front());
                queued_.pop_front();
            }
            try {
                item.completion = item.work();
            } catch (...) {
                failed_ = true;
            }
            item.work = {};
            {
                std::lock_guard<std::mutex> lock(mutex_);
                done_.push_back(std::move(item));
            }
        }
    }
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<Item> queued_, done_;
    size_t jobs_ = 0, bytes_ = 0;
    bool stopping_ = false;
    std::atomic<bool> failed_{false};
    std::thread thread_;
};
}  // namespace km3::core
