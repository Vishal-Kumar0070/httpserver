#pragma once
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <mutex>
#include <queue>
#include <thread>
#include <unistd.h>
#include <vector>

// A fixed number of worker threads that take connection fds from a shared queue.
//
//   accept loop --push(fd)--> [ queue ] --pop--> worker 1..N --> job(fd)
//
// The mutex protects the queue; the condition variable lets idle workers sleep
// (using no CPU) until there is something to do.
class ThreadPool {
public:
    ThreadPool(std::size_t workers, std::function<void(int)> job) : job_(std::move(job)) {
        for (std::size_t i = 0; i < workers; ++i)
            threads_.emplace_back([this] { workerLoop(); });
    }

    ~ThreadPool() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_ = true;
        }
        cv_.notify_all();                       // wake every sleeping worker
        for (auto& t : threads_) t.join();      // wait for them to finish current work
        while (!queue_.empty()) {               // connections nobody got to: hang up
            ::close(queue_.front());
            queue_.pop();
        }
    }

    // Returns false if the queue is full (the caller should answer 503).
    bool tryPush(int fd, std::size_t maxQueue) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (queue_.size() >= maxQueue) return false;
            queue_.push(fd);
        }
        cv_.notify_one();  // wake exactly one worker
        return true;
    }

private:
    void workerLoop() {
        for (;;) {
            int fd;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                // wait() releases the mutex while sleeping and re-takes it on wake-up.
                // The predicate guards against "spurious wake-ups".
                cv_.wait(lock, [this] { return stop_ || !queue_.empty(); });
                if (stop_) return;
                fd = queue_.front();
                queue_.pop();
            }
            job_(fd);  // run OUTSIDE the lock so other workers can take jobs meanwhile
        }
    }

    std::function<void(int)> job_;
    std::vector<std::thread> threads_;
    std::queue<int> queue_;
    std::mutex mutex_;
    std::condition_variable cv_;
    bool stop_ = false;
};
