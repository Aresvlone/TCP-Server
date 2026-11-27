#include "thread_pool.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>
#include <vector>

#if __has_include(<gtest/gtest.h>)
#include <gtest/gtest.h>
#define HAS_GTEST 1
#else
#include <cassert>
#define HAS_GTEST 0
#endif

namespace {

// Test 1: 1000 jobs incrementing std::atomic<int> equals 1000
void testSubmits1000Jobs() {
    std::atomic<int> counter{0};
    {
        ThreadPool pool(4);
        for (int i = 0; i < 1000; ++i) {
            pool.submit([&counter]() {
                counter.fetch_add(1, std::memory_order_relaxed);
            });
        }

        // Wait for all 1000 jobs to finish processing
        const auto start = std::chrono::steady_clock::now();
        while (counter.load(std::memory_order_relaxed) < 1000) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if (std::chrono::steady_clock::now() - start > std::chrono::seconds(5)) {
                break;
            }
        }
    }
#if HAS_GTEST
    EXPECT_EQ(counter.load(), 1000);
#else
    assert(counter.load() == 1000);
#endif
}

// Test 2: Jobs submitted from multiple threads concurrently
void testConcurrentSubmissions() {
    std::atomic<int> counter{0};
    constexpr int kProducers = 10;
    constexpr int kJobsPerProducer = 100;
    constexpr int kTotalJobs = kProducers * kJobsPerProducer; // 1000

    {
        ThreadPool pool(4);
        std::vector<std::thread> producers;
        producers.reserve(kProducers);

        for (int p = 0; p < kProducers; ++p) {
            producers.emplace_back([&pool, &counter]() {
                for (int j = 0; j < kJobsPerProducer; ++j) {
                    pool.submit([&counter]() {
                        counter.fetch_add(1, std::memory_order_relaxed);
                    });
                }
            });
        }

        for (auto& producer : producers) {
            producer.join();
        }

        // Wait for all 1000 jobs to finish
        const auto start = std::chrono::steady_clock::now();
        while (counter.load(std::memory_order_relaxed) < kTotalJobs) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if (std::chrono::steady_clock::now() - start > std::chrono::seconds(5)) {
                break;
            }
        }
    }
#if HAS_GTEST
    EXPECT_EQ(counter.load(), kTotalJobs);
#else
    assert(counter.load() == kTotalJobs);
#endif
}

// Test 3: Destructor joins cleanly with no hang
void testDestructorJoinsCleanlyNoHang() {
    const auto start = std::chrono::steady_clock::now();
    {
        ThreadPool pool(8);
        for (int i = 0; i < 20; ++i) {
            pool.submit([]() {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            });
        }
        // Pool goes out of scope: stops accepting, wakes all workers, and joins without hanging
    }
    const auto elapsed = std::chrono::steady_clock::now() - start;
#if HAS_GTEST
    EXPECT_LT(elapsed, std::chrono::seconds(2));
#else
    assert(elapsed < std::chrono::seconds(2));
#endif

    // Verify an idle pool also destructs immediately
    const auto start_idle = std::chrono::steady_clock::now();
    {
        ThreadPool idle_pool(4);
    }
    const auto elapsed_idle = std::chrono::steady_clock::now() - start_idle;
#if HAS_GTEST
    EXPECT_LT(elapsed_idle, std::chrono::seconds(1));
#else
    assert(elapsed_idle < std::chrono::seconds(1));
#endif
}

}  // namespace

#if HAS_GTEST
TEST(ThreadPoolTest, Submits1000Jobs) {
    testSubmits1000Jobs();
}

TEST(ThreadPoolTest, ConcurrentSubmissionsFromMultipleThreads) {
    testConcurrentSubmissions();
}

TEST(ThreadPoolTest, DestructorJoinsCleanlyNoHang) {
    testDestructorJoinsCleanlyNoHang();
}
#else
int main() {
    std::cout << "Running ThreadPool tests...\n";
    testSubmits1000Jobs();
    std::cout << "  -> Submits1000Jobs passed\n";
    testConcurrentSubmissions();
    std::cout << "  -> ConcurrentSubmissionsFromMultipleThreads passed\n";
    testDestructorJoinsCleanlyNoHang();
    std::cout << "  -> DestructorJoinsCleanlyNoHang passed\n";
    std::cout << "All ThreadPool tests passed successfully!\n";
    return 0;
}
#endif
