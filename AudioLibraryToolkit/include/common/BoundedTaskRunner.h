#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace BoundedTaskRunner
{
    class Executor
    {
    public:
        explicit Executor(std::size_t maxWorkers)
        {
            if (maxWorkers == 0)
            {
                throw std::invalid_argument("maxWorkers must be greater than zero.");
            }

            _workers.reserve(maxWorkers);
            try
            {
                for (std::size_t workerIndex = 0; workerIndex < maxWorkers; ++workerIndex)
                {
                    _workers.emplace_back([this, workerIndex]() { RunWorker(workerIndex); });
                }
            }
            catch (...)
            {
                Shutdown();
                throw;
            }
        }

        Executor(const Executor&) = delete;
        Executor& operator=(const Executor&) = delete;

        ~Executor()
        {
            Shutdown();
        }

        template <typename Task>
        void ForEach(std::size_t taskCount, Task&& task)
        {
            if (taskCount == 0)
            {
                return;
            }

            std::function<void(std::size_t)> nextTask(std::forward<Task>(task));
            std::unique_lock dispatchLock(_dispatchMutex);
            {
                std::lock_guard lock(_mutex);
                if (_stopping)
                {
                    throw std::logic_error("Cannot submit work to a stopped executor.");
                }
                _taskCount = taskCount;
                _nextIndex.store(0, std::memory_order_relaxed);
                _workerErrors.assign(taskCount, nullptr);
                _activeWorkers = std::min(taskCount, _workers.size());
                _remainingWorkers = _activeWorkers;
                _task = std::move(nextTask);
                ++_generation;
            }
            _workAvailable.notify_all();

            {
                std::unique_lock lock(_mutex);
                _workCompleted.wait(lock, [this]() { return _remainingWorkers == 0; });
                _task = {};
            }
            for (const auto& workerError : _workerErrors)
            {
                if (workerError)
                {
                    std::rethrow_exception(workerError);
                }
            }
        }

    private:
        void RunWorker(std::size_t workerIndex)
        {
            std::uint64_t observedGeneration = 0;
            std::unique_lock lock(_mutex);
            for (;;)
            {
                _workAvailable.wait(lock, [this, observedGeneration]() {
                    return _stopping || _generation != observedGeneration;
                });
                if (_stopping)
                {
                    return;
                }
                observedGeneration = _generation;
                if (workerIndex >= _activeWorkers)
                {
                    continue;
                }

                lock.unlock();
                for (;;)
                {
                    const std::size_t taskIndex = _nextIndex.fetch_add(1, std::memory_order_relaxed);
                    if (taskIndex >= _taskCount)
                    {
                        break;
                    }
                    try
                    {
                        _task(taskIndex);
                    }
                    catch (...)
                    {
                        _workerErrors[taskIndex] = std::current_exception();
                    }
                }
                lock.lock();
                if (--_remainingWorkers == 0)
                {
                    _workCompleted.notify_one();
                }
            }
        }

        void Shutdown()
        {
            {
                std::lock_guard lock(_mutex);
                _stopping = true;
            }
            _workAvailable.notify_all();
            for (auto& worker : _workers)
            {
                if (worker.joinable())
                {
                    worker.join();
                }
            }
        }

        std::vector<std::thread> _workers;
        std::atomic_size_t _nextIndex{ 0 };
        std::function<void(std::size_t)> _task;
        std::vector<std::exception_ptr> _workerErrors;
        std::size_t _taskCount{ 0 };
        std::size_t _activeWorkers{ 0 };
        std::size_t _remainingWorkers{ 0 };
        std::uint64_t _generation{ 0 };
        bool _stopping{ false };
        std::mutex _mutex;
        std::mutex _dispatchMutex;
        std::condition_variable _workAvailable;
        std::condition_variable _workCompleted;
    };

    // The task may be called concurrently and must support simultaneous invocations.
    template <typename Task>
    void ForEach(std::size_t taskCount, std::size_t maxWorkers, Task&& task)
    {
        if (taskCount == 0)
        {
            return;
        }
        if (maxWorkers == 0)
        {
            throw std::invalid_argument("maxWorkers must be greater than zero.");
        }

        Executor executor(std::min(taskCount, maxWorkers));
        executor.ForEach(taskCount, std::forward<Task>(task));
    }
}
