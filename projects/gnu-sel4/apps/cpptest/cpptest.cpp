/*
 * cpptest: verifies C++17 (libc++, libc++abi, libunwind, std::thread, exceptions).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <atomic>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

static std::mutex g_mtx;
static std::atomic<int> g_sum{0};

static void worker(int n)
{
    for (int i = 0; i < n; i++) {
        std::lock_guard<std::mutex> lk(g_mtx);
        g_sum.fetch_add(1, std::memory_order_relaxed);
    }
}

int main()
{
    std::vector<std::string> items = {"gnu", "sel4", "cloud"};
    if (items.size() != 3 || items[1] != "sel4") return 1;

    bool caught = false;
    try {
        throw std::runtime_error("test_exc");
    } catch (const std::exception &e) {
        caught = (std::string(e.what()) == "test_exc");
    }
    if (!caught) return 2;

    std::vector<std::thread> threads;
    for (int i = 0; i < 4; i++) threads.emplace_back(worker, 250);
    for (auto &t : threads) t.join();
    if (g_sum.load() != 1000) return 3;

    std::cout << "cpptest: all checks passed\n";
    return 0;
}
