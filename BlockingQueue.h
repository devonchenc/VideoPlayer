#pragma once

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <queue>
#include <stop_token>

template<class T>
class CBlockingQueue
{
public:
    explicit CBlockingQueue(std::size_t capacity)
        : m_capacity(std::max<std::size_t>(1, capacity))
    {
    }
    ~CBlockingQueue() = default;

    CBlockingQueue(const CBlockingQueue&) = delete;
    CBlockingQueue& operator=(const CBlockingQueue&) = delete;
    CBlockingQueue(CBlockingQueue&&) = delete;
    CBlockingQueue& operator=(CBlockingQueue&&) = delete;

public:
    void SetCapacity(size_t capacity)
    {
        {
            std::lock_guard lock(m_mutex);
            m_capacity = std::max<std::size_t>(1, capacity);
        }

        m_notFull.notify_all();
    }

    bool Push(T&& item, std::stop_token stopToken)
    {
        {
            std::unique_lock lock(m_mutex);

            const bool ready = m_notFull.wait(lock, stopToken, [this] { return m_closed || m_dropOldestWhenFull || m_queue.size() < m_capacity; });

            if (!ready || m_closed || stopToken.stop_requested())
                return false;

            if (m_dropOldestWhenFull && m_queue.size() >= m_capacity)
                m_queue.pop();

            m_queue.push(std::move(item));
        }

        m_notEmpty.notify_one();

        return true;
    }

    bool Pop(T& item, std::stop_token stopToken)
    {
        {
            std::unique_lock lock(m_mutex);

            const bool ready = m_notEmpty.wait(lock, stopToken, [this] { return m_closed || !m_queue.empty(); });

            if (!ready || m_queue.empty())
                return false;

            item = std::move(m_queue.front());
            m_queue.pop();
        }

        m_notFull.notify_one();

        return true;
    }

    bool TryPop(T& item)
    {
        {
            std::lock_guard lock(m_mutex);

            if (m_queue.empty())
                return false;

            item = std::move(m_queue.front());
            m_queue.pop();
        }

        m_notFull.notify_one();

        return true;
    }

    void SetDropOldestWhenFull(bool enabled)
    {
        {
            std::lock_guard lock(m_mutex);
            m_dropOldestWhenFull = enabled;
        }

        m_notFull.notify_all();
    }

    void Clear()
    {
        {
            std::queue<T> q;
            std::lock_guard lock(m_mutex);
            q.swap(m_queue);
        }

        m_notFull.notify_all();
    }

    void Close()
    {
        {
            std::lock_guard lock(m_mutex);
            m_closed = true;
        }

        m_notEmpty.notify_all();
        m_notFull.notify_all();
    }

    void Reset()
    {
        {
            std::queue<T> q;
            std::lock_guard lock(m_mutex);
            q.swap(m_queue);
            m_closed = false;
        }

        m_notEmpty.notify_all();
        m_notFull.notify_all();
    }

    bool Empty() const
    {
        std::lock_guard lock(m_mutex);
        return m_queue.empty();
    }

    std::size_t Size() const
    {
        std::lock_guard lock(m_mutex);
        return m_queue.size();
    }

    std::size_t Capacity() const
    {
        std::lock_guard lock(m_mutex);
        return m_capacity;
    }

private:
    mutable std::mutex m_mutex;
    std::condition_variable_any m_notEmpty;
    std::condition_variable_any m_notFull;
    std::queue<T> m_queue;
    std::size_t m_capacity{ 1 };
    bool m_closed{ false };
    bool m_dropOldestWhenFull{ false };
};
