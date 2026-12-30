#pragma once

#include <array>
#include <string>
#include <functional>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>

#include <SDL3/SDL.h>   // SDL_Event (handle_event), SDL_RegisterEvents

namespace Foyer {
    struct JobResult {
        bool ok = false;
        int exit_code = -1;
        std::string output;
    };

    // Runs system commands on worker threads; results are delivered to the
    // main loop via SDL user events (pump()). Streaming jobs post progress
    // lines as they arrive. Nothing blocks the UI thread.
    class JobQueue {
    public:
        // Each lane has its own worker and runs its jobs in order. Internet
        // lookups take the Network lane: one that waits for its timeout must
        // not hold up volume, status or settings commands.
        enum class Lane { System, Network };

        JobQueue();
        ~JobQueue();

        // Run a command; on_done is invoked on the main thread (via pump()).
        uint32_t run(const std::string &command, std::function<void(const JobResult&)> on_done,
                     Lane lane = Lane::System);

        // Run a command, streaming stdout lines to on_progress as they arrive.
        uint32_t run_stream(const std::string &command,
                            std::function<void(const std::string&)> on_progress,
                            std::function<void(const JobResult&)> on_done,
                            Lane lane = Lane::System);

        // Call from the main loop when a job user-event is received.
        // Returns true if the event was a job event.
        bool handle_event(const SDL_Event &event);
        // True while any job is queued, running, or awaiting delivery.
        bool busy();
        // Queued system jobs are still run; queued lookups are dropped.
        void stop();

        // Registered with SDL_RegisterEvents on first use. (The previous
        // hard-coded 0x8000000x values were outside SDL's user-event range,
        // so SDL_PushEvent silently dropped every job result.)
        static uint32_t evt_done();
        static uint32_t evt_progress();

    private:
        struct Job {
            uint32_t id = 0;
            std::string command;
            std::function<void(const JobResult&)> on_done;
            std::function<void(const std::string&)> on_progress;
            std::string output;
            std::deque<std::string> progress;
            JobResult result;
            std::mutex mutex;
        };

        struct Worker {
            std::deque<std::shared_ptr<Job>> queue;
            std::condition_variable cv;
            std::thread thread;
        };

        void worker_loop(Worker &w);
        void execute(std::shared_ptr<Job> job);

        std::mutex mutex_;   // jobs_, the workers' queues, next_id_, stop_
        std::map<uint32_t, std::shared_ptr<Job>> jobs_;
        uint32_t next_id_ = 1;
        bool stop_ = false;
        std::array<Worker, 2> workers_;   // by Lane
    };
}
