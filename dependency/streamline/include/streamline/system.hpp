#pragma once
#include <streamline/task.hpp>

#include <memory>
#include <mutex>
#include <thread>
#include <typeindex>
#include <unordered_map>
#include <vector>

#include <loglet/loglet.hpp>
#include <scheduler/scheduler.hpp>

LOGLET_MODULE_FORWARD_REF(streamline);
#undef LOGLET_CURRENT_MODULE
#define LOGLET_CURRENT_MODULE &LOGLET_MODULE_REF(streamline)

namespace streamline {
class System {
public:
    System() : mScheduler(nullptr), mSyncMode(false) {}
    System(scheduler::Scheduler& scheduler) : mScheduler(&scheduler), mSyncMode(false) {}

    /// Enable synchronous mode: push() dispatches immediately instead of queuing.
    void           set_sync_mode(bool enabled) { mSyncMode = enabled; }
    NODISCARD bool sync_mode() const { return mSyncMode; }

    ~System() { cancel(); }

    System(System const&)            = delete;
    System(System&&)                 = delete;
    System& operator=(System const&) = delete;

    System& operator=(System&& other) NOEXCEPT {
        if (this != &other) {
            cancel();
            mScheduler       = other.mScheduler;
            mQueues          = std::move(other.mQueues);
            other.mScheduler = nullptr;
        }
        return *this;
    }

    template <typename Consumer, typename... Args>
    void add_consumer(Args&&... args) {
        FUNCTION_SCOPE();
        using DataType = typename Consumer::DataType;
        VERBOSEF("add consumer %s (%s)", typeid(Consumer).name(), TypeName<DataType>::name());

        if (!mScheduler && !mSyncMode) {
            WARNF("invalid system state");
            return;
        }

        auto queue = get_or_create_queue<DataType>();
        if (queue) {
            queue->add_consumer(
                std::unique_ptr<Consumer>(new Consumer(std::forward<Args>(args)...)));
        }
    }

    template <typename Inspector, typename... Args>
    Inspector* add_inspector(Args&&... args) {
        FUNCTION_SCOPE();
        using DataType = typename Inspector::DataType;
        VERBOSEF("add inspector %s (%s)", typeid(Inspector).name(), TypeName<DataType>::name());

        if (!mScheduler && !mSyncMode) {
            WARNF("invalid system state");
            return nullptr;
        }

        auto queue = get_or_create_queue<DataType>();
        if (queue) {
            auto inspector = new Inspector(std::forward<Args>(args)...);
            queue->add_inspector(std::unique_ptr<Inspector>(inspector));
            return inspector;
        }
        return nullptr;
    }

    template <typename DataType>
    void push(DataType&& data, uint64_t tag = 0) {
        FUNCTION_SCOPE();
        VERBOSEF("push %s", TypeName<typename std::decay<DataType>::type>::name());

        if (mSyncMode) {
            auto queue = get_queue<DataType>();
            if (queue) {
                queue->dispatch_sync(*this, std::forward<DataType>(data), tag);
            }
            return;
        }

        if (!mScheduler) {
            WARNF("invalid system state");
            return;
        }

        auto queue = get_queue<DataType>();
        if (queue) {
            queue->push(std::forward<DataType>(data), tag);
        }
    }

    void cancel() {
        FUNCTION_SCOPE();
        for (auto& it : mQueues) {
            auto queue = static_cast<QueueTaskBase*>(it.second.get());
            queue->cancel();
        }
        mScheduler = nullptr;
    }

protected:
    template <typename DataType>
    QueueTask<DataType>* get_or_create_queue() {
        FUNCTION_SCOPE();
        auto it = mQueues.find(std::type_index(typeid(DataType)));
        if (it == mQueues.end()) {
            VERBOSEF("created queue for %s", TypeName<DataType>::name());
            auto queue = std::shared_ptr<QueueTask<DataType>>(new QueueTask<DataType>(*this));
            if (mScheduler && !mSyncMode) {
                queue->schedule(mScheduler);
            }
            mQueues[std::type_index(typeid(DataType))] = std::move(queue);
        }

        auto queue =
            static_cast<QueueTask<DataType>*>(mQueues[std::type_index(typeid(DataType))].get());
        return queue;
    }

    template <typename DataType>
    QueueTask<DataType>* get_queue() {
        FUNCTION_SCOPE();
        auto it = mQueues.find(std::type_index(typeid(DataType)));
        if (it != mQueues.end()) {
            return static_cast<QueueTask<DataType>*>(it->second.get());
        }
        return nullptr;
    }

private:
    scheduler::Scheduler*                                      mScheduler;
    bool                                                       mSyncMode;
    std::unordered_map<std::type_index, std::shared_ptr<void>> mQueues;
};
}  // namespace streamline

#undef LOGLET_CURRENT_MODULE
