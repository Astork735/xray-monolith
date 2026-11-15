#pragma once
#include <atomic>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

namespace vr
{
// Started/reaped on the game thread. Workers own immutable snapshots only.
// Joining includes capture destruction, unlike a completion counter.
class ContactWorkers
{
    struct Job { std::thread thread; std::shared_ptr<std::atomic<bool>> done; };
    std::vector<Job> jobs;
public:
    ~ContactWorkers() { Wait(); }
    void Wait()
    {
        for (auto& job:jobs) if (job.thread.joinable()) job.thread.join();
        jobs.clear();
    }
    template<class Work> void Start(Work work)
    {
        for (auto it=jobs.begin();it!=jobs.end();)
            if (it->done->load(std::memory_order_acquire))
            { it->thread.join(); it=jobs.erase(it); }
            else ++it;
        auto done=std::make_shared<std::atomic<bool>>(false);
        // Reserve before launching so allocation failure cannot abandon a thread.
        jobs.reserve(jobs.size()+1);
        std::thread thread([done,work=std::move(work)]() mutable
        { work(); done->store(true,std::memory_order_release); });
        jobs.push_back({std::move(thread),done});
    }
};
}
