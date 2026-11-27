#include "thread_pool.h"

ThreadPool::ThreadPool(std::size_t n) {
    // If 0 threads are requested, default to 1 worker so submitted jobs can be processed.
    if (n == 0) {
        n = 1;
    }

    workers_.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        workers_.emplace_back([this]() {
            while (true) {
                std::function<void()> job;
                {
                    // Synchronization step 1: Lock the mutex to inspect shared state (stop_ flag and jobs_ queue).
                    std::unique_lock<std::mutex> lock(mutex_);

                    // Synchronization step 2: Wait until either the pool is stopped or a job is available.
                    // The predicate handles spurious wakeups by verifying the condition before proceeding.
                    cv_.wait(lock, [this]() {
                        return stop_ || !jobs_.empty();
                    });

                    // Synchronization step 3: Check if the pool is stopping.
                    // Per policy ("finish queued jobs? No: stop accepting, wake all, join all"),
                    // if stop_ is true, do not finish remaining queued jobs; exit immediately.
                    if (stop_) {
                        break;
                    }

                    // Synchronization step 4: Dequeue the next pending job from the queue.
                    job = std::move(jobs_.front());
                    jobs_.pop();

                    // Synchronization step 5: Mutex lock is released here as the unique_lock leaves scope.
                }

                // Synchronization step 6: Execute the job outside of the lock so other workers can dequeue concurrently.
                if (job) {
                    job();
                }
            }
        });
    }
}

void ThreadPool::submit(std::function<void()> job) {
    {
        // Synchronization step 1: Lock the mutex to safely check the stop flag and modify the job queue.
        std::lock_guard<std::mutex> lock(mutex_);

        // Synchronization step 2: If the pool has already been stopped, reject and stop accepting new jobs.
        if (stop_) {
            return;
        }

        // Synchronization step 3: Push the new task into the FIFO job queue.
        jobs_.push(std::move(job));

        // Synchronization step 4: Mutex lock is released here as lock_guard leaves scope.
    }

    // Synchronization step 5: Notify one waiting worker thread that a new task is ready for execution.
    cv_.notify_one();
}

ThreadPool::~ThreadPool() {
    {
        // Synchronization step 1: Lock the mutex before updating the stop flag.
        std::lock_guard<std::mutex> lock(mutex_);

        // Synchronization step 2: Set stop flag to true so submit() stops accepting new jobs.
        stop_ = true;

        // Synchronization step 3: Mutex lock is released here as lock_guard leaves scope.
    }

    // Synchronization step 4: Wake up all sleeping worker threads so they observe stop_ == true and exit.
    cv_.notify_all();

    // Synchronization step 5: Join all worker threads to guarantee clean thread termination with no hangs.
    for (std::thread& worker : workers_) {
        if (worker.joinable()) {
            worker.join();
        }
    }
}
