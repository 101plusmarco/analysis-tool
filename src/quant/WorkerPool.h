#pragma once

#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

namespace fiskal::quant {

struct JobHandle {
    uint64_t id = 0;
    std::string label;
    std::atomic<float> progress{0.0f};
    std::atomic<bool> cancelled{false};
    std::atomic<bool> finished{false};
    std::string error;

    void setProgress(float p) noexcept {
        if (!std::isfinite(p)) return;
        if (p < 0.0f) p = 0.0f;
        if (p > 1.0f) p = 1.0f;
        progress.store(p, std::memory_order_relaxed);
    }
    bool isCancelled() const noexcept {
        return cancelled.load(std::memory_order_relaxed);
    }
};

struct WorkerStatusSnapshot {
    bool busy = false;
    uint64_t active_job_id = 0;
    std::string active_label;
    float progress = 0.0f;
    size_t queued_count = 0;
};

class WorkerPool {
public:
    WorkerPool();
    ~WorkerPool();

    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;

    // Submit a background job. `work` runs on the worker thread; `on_complete` runs
    // on the UI thread when `pollCompleted()` is called.
    std::shared_ptr<JobHandle> submit(
        std::string label,
        std::function<void(JobHandle&)> work,
        std::function<void(const JobHandle&)> on_complete = nullptr);

    void cancelActive();

    // Must be called from the UI/main thread each frame to execute completion callbacks.
    void pollCompleted();

    WorkerStatusSnapshot status() const;

private:
    struct PendingJob {
        std::shared_ptr<JobHandle> handle;
        std::function<void(JobHandle&)> work;
        std::function<void(const JobHandle&)> on_complete;
    };

    struct CompletedJob {
        std::shared_ptr<JobHandle> handle;
        std::function<void(const JobHandle&)> on_complete;
    };

    void workerLoop();

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::queue<PendingJob> pending_;
    std::vector<CompletedJob> completed_;
    std::shared_ptr<JobHandle> active_;
    uint64_t next_id_ = 1;
    bool stopping_ = false;
    std::thread worker_;
};

} // namespace fiskal::quant
