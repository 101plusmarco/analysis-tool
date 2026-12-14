#include "quant/WorkerPool.h"

#include <exception>

namespace fiskal::quant {

WorkerPool::WorkerPool() {
    worker_ = std::thread([this]() { workerLoop(); });
}

WorkerPool::~WorkerPool() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
        if (active_) {
            active_->cancelled.store(true, std::memory_order_relaxed);
        }
        while (!pending_.empty()) {
            auto& pj = pending_.front();
            if (pj.handle) {
                pj.handle->cancelled.store(true, std::memory_order_relaxed);
                pj.handle->finished.store(true, std::memory_order_release);
            }
            pending_.pop();
        }
    }
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

std::shared_ptr<JobHandle> WorkerPool::submit(
    std::string label,
    std::function<void(JobHandle&)> work,
    std::function<void(const JobHandle&)> on_complete) {
    auto handle = std::make_shared<JobHandle>();
    handle->label = std::move(label);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        handle->id = next_id_++;
        pending_.push(PendingJob{handle, std::move(work), std::move(on_complete)});
    }
    cv_.notify_one();
    return handle;
}

void WorkerPool::cancelActive() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (active_) {
        active_->cancelled.store(true, std::memory_order_relaxed);
    } else if (!pending_.empty() && pending_.front().handle) {
        pending_.front().handle->cancelled.store(true, std::memory_order_relaxed);
    }
}

void WorkerPool::pollCompleted() {
    while (true) {
        CompletedJob item;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (completed_.empty()) return;
            item = std::move(completed_.front());
            completed_.erase(completed_.begin());
        }
        if (item.on_complete) {
            item.on_complete(*item.handle);
        }
    }
}

WorkerStatusSnapshot WorkerPool::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    WorkerStatusSnapshot snap;
    snap.queued_count = pending_.size();
    if (active_) {
        snap.busy = true;
        snap.active_job_id = active_->id;
        snap.active_label = active_->label;
        snap.progress = active_->progress.load(std::memory_order_relaxed);
    }
    return snap;
}

void WorkerPool::workerLoop() {
    while (true) {
        PendingJob job;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this]() { return stopping_ || !pending_.empty(); });
            if (stopping_) return;
            job = std::move(pending_.front());
            pending_.pop();
            active_ = job.handle;
        }

        if (job.work && !job.handle->isCancelled()) {
            try {
                job.work(*job.handle);
            } catch (const std::exception& ex) {
                job.handle->error = ex.what();
            } catch (...) {
                job.handle->error = "Unknown background job exception.";
            }
        }

        job.handle->setProgress(1.0f);
        job.handle->finished.store(true, std::memory_order_release);

        {
            std::lock_guard<std::mutex> lock(mutex_);
            active_.reset();
            completed_.push_back(CompletedJob{job.handle, std::move(job.on_complete)});
        }
    }
}

} // namespace fiskal::quant
