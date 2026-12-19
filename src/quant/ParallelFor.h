#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace fiskal::quant {

namespace detail {

inline thread_local bool g_in_parallel_for = false;

class ParallelPool {
public:
    ParallelPool() {
        const unsigned int hw = std::thread::hardware_concurrency();
        total_threads_ = std::clamp(hw == 0 ? 4u : hw, 1u, 16u);
        const size_t workers = (total_threads_ > 1) ? static_cast<size_t>(total_threads_ - 1) : 0;
        workers_.reserve(workers);
        for (size_t i = 0; i < workers; ++i) {
            workers_.emplace_back([this]() { workerLoop(); });
        }
    }

    ~ParallelPool() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            stop_ = true;
            ++epoch_;
        }
        cv_work_.notify_all();
        for (auto& t : workers_) {
            if (t.joinable()) t.join();
        }
    }

    ParallelPool(const ParallelPool&) = delete;
    ParallelPool& operator=(const ParallelPool&) = delete;

    unsigned int threadCount() const noexcept { return total_threads_; }

    template <typename Fn>
    void run(size_t begin, size_t end, Fn&& fn, size_t min_chunk) {
        if (begin >= end) return;
        const size_t total = end - begin;
        if (g_in_parallel_for || workers_.empty() || total <= min_chunk) {
            for (size_t i = begin; i < end; ++i) fn(i);
            return;
        }

        // Only one top-level parallelFor dispatch executes across the pool at a time;
        // nested or concurrent callers fall back cleanly to sequential execution without deadlocking.
        std::unique_lock<std::mutex> dispatch_lk(dispatch_mu_, std::try_to_lock);
        if (!dispatch_lk.owns_lock()) {
            for (size_t i = begin; i < end; ++i) fn(i);
            return;
        }

        const size_t chunk = std::max<size_t>(min_chunk,
                                              (total + static_cast<size_t>(total_threads_) * 4 - 1) /
                                                  (static_cast<size_t>(total_threads_) * 4));
        const size_t active_workers = std::min(workers_.size(), (total + chunk - 1) / chunk - 1);
        if (active_workers == 0) {
            for (size_t i = begin; i < end; ++i) fn(i);
            return;
        }

        std::atomic<size_t> next_idx{begin};
        std::exception_ptr first_exc = nullptr;
        std::mutex exc_mu;

        auto execChunks = [&]() {
            const bool prev_flag = g_in_parallel_for;
            g_in_parallel_for = true;
            try {
                while (true) {
                    const size_t lo = next_idx.fetch_add(chunk, std::memory_order_relaxed);
                    if (lo >= end) break;
                    const size_t hi = std::min(end, lo + chunk);
                    for (size_t i = lo; i < hi; ++i) {
                        fn(i);
                    }
                }
            } catch (...) {
                std::lock_guard<std::mutex> elk(exc_mu);
                if (!first_exc) first_exc = std::current_exception();
            }
            g_in_parallel_for = prev_flag;
        };

        {
            std::lock_guard<std::mutex> lk(mu_);
            current_task_ = [&execChunks]() { execChunks(); };
            workers_to_wake_ = workers_.size();
            workers_remaining_ = workers_.size();
            ++epoch_;
        }
        cv_work_.notify_all();

        // Calling thread participates as a worker
        execChunks();

        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_done_.wait(lk, [this]() { return workers_remaining_ == 0; });
            current_task_ = nullptr;
        }

        if (first_exc) std::rethrow_exception(first_exc);
    }

private:
    void workerLoop() {
        uint64_t seen_epoch = 0;
        while (true) {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lk(mu_);
                cv_work_.wait(lk, [this, seen_epoch]() { return stop_ || epoch_ != seen_epoch; });
                if (stop_) return;
                seen_epoch = epoch_;
                task = current_task_;
            }
            if (task) task();
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (--workers_remaining_ == 0) {
                    cv_done_.notify_one();
                }
            }
        }
    }

    unsigned int total_threads_ = 1;
    std::vector<std::thread> workers_;
    std::mutex dispatch_mu_;
    std::mutex mu_;
    std::condition_variable cv_work_;
    std::condition_variable cv_done_;
    std::function<void()> current_task_;
    uint64_t epoch_ = 0;
    size_t workers_to_wake_ = 0;
    size_t workers_remaining_ = 0;
    bool stop_ = false;
};

inline ParallelPool& globalParallelPool() {
    static ParallelPool pool;
    return pool;
}

} // namespace detail

inline unsigned int hardwareWorkerCount() noexcept {
    return detail::globalParallelPool().threadCount();
}

template <typename Fn>
void parallelFor(size_t begin, size_t end, Fn&& fn, size_t min_chunk = 1) {
    detail::globalParallelPool().run(begin, end, std::forward<Fn>(fn), min_chunk);
}

} // namespace fiskal::quant
