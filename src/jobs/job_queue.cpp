#include <cstdio>
#include <cstdint>
#include <sys/wait.h>

#include <SDL3/SDL.h>

#include "job_queue.hpp"
#include "../render/logger.hpp"

Foyer::JobQueue::JobQueue()
{
    for (auto &w : workers_)
        w.thread = std::thread([this, &w] { worker_loop(w); });
}

Foyer::JobQueue::~JobQueue()
{
    stop();
}

void Foyer::JobQueue::stop()
{
    {
        std::unique_lock lock(mutex_);
        if (stop_) return;
        stop_ = true;
        auto &lookups = workers_[(size_t) Lane::Network].queue;
        for (auto &job : lookups) jobs_.erase(job->id);
        lookups.clear();
    }
    for (auto &w : workers_) w.cv.notify_all();
    for (auto &w : workers_)
        if (w.thread.joinable()) w.thread.join();
}

uint32_t Foyer::JobQueue::run(const std::string &command, std::function<void(const JobResult&)> on_done, Lane lane)
{
    return run_stream(command, nullptr, std::move(on_done), lane);
}

uint32_t Foyer::JobQueue::run_stream(const std::string &command,
                                  std::function<void(const std::string&)> on_progress,
                                  std::function<void(const JobResult&)> on_done, Lane lane)
{
    uint32_t id;
    auto job = std::make_shared<Job>();
    job->command = command;
    job->on_done = std::move(on_done);
    job->on_progress = std::move(on_progress);
    Worker &w = workers_[(size_t) lane];
    {
        std::unique_lock lock(mutex_);
        id = job->id = next_id_++;
        jobs_[id] = job;
        w.queue.push_back(std::move(job));
    }
    w.cv.notify_one();
    Foyer::logger::debug("Job {} queued: {}", id, command);
    return id;
}

void Foyer::JobQueue::worker_loop(Worker &w)
{
    while (true) {
        std::shared_ptr<Job> job;
        {
            std::unique_lock lock(mutex_);
            w.cv.wait(lock, [&]{ return stop_ || !w.queue.empty(); });
            if (w.queue.empty())
                break;   // stopping
            job = std::move(w.queue.front());
            w.queue.pop_front();
        }
        execute(std::move(job));
    }
}

void Foyer::JobQueue::execute(std::shared_ptr<Job> job)
{
    FILE *fp = popen(job->command.c_str(), "r");
    if (!fp) {
        std::unique_lock lock(job->mutex);
        job->result.ok = false;
        job->result.exit_code = -1;
        job->result.output = "popen failed";
    }
    else {
        char buf[2048];
        std::string line;
        bool streaming = (bool) job->on_progress;
        while (fgets(buf, sizeof(buf), fp)) {
            line += buf;
            if (line.size() >= sizeof(buf)) {
                // very long line; flush what we have
                std::unique_lock lock(job->mutex);
                job->output += line;
                if (streaming) job->progress.push_back(line);
                if (streaming) {
                    SDL_Event e; e.type = evt_progress(); e.user.data1 = (void*)(intptr_t) job->id;
                    SDL_PushEvent(&e);
                }
                line.clear();
            }
            else if (line.back() == '\n') {
                line.pop_back();
                std::unique_lock lock(job->mutex);
                job->output += line + "\n";
                if (streaming) job->progress.push_back(line);
                if (streaming) {
                    SDL_Event e; e.type = evt_progress(); e.user.data1 = (void*)(intptr_t) job->id;
                    SDL_PushEvent(&e);
                }
                line.clear();
            }
        }
        if (!line.empty()) {
            std::unique_lock lock(job->mutex);
            job->output += line;
            if (streaming) job->progress.push_back(line);
        }
        int status = pclose(fp);
        int code = (status >= 0 && WIFEXITED(status)) ? WEXITSTATUS(status) : -1;
        std::unique_lock lock(job->mutex);
        job->result.ok = (status == 0);
        job->result.exit_code = code;
        job->result.output = job->output;
        if (!job->result.ok) {
            std::string tail = job->output.size() > 300 ? job->output.substr(job->output.size() - 300) : job->output;
            while (!tail.empty() && (tail.back() == '\n' || tail.back() == ' ')) tail.pop_back();
            Foyer::logger::warn("Job {} failed (exit {}): {}{}{}", job->id, code, job->command,
                             tail.empty() ? "" : " -> ", tail);
        }
    }
    SDL_Event e; e.type = evt_done(); e.user.data1 = (void*)(intptr_t) job->id;
    SDL_PushEvent(&e);
}

bool Foyer::JobQueue::handle_event(const SDL_Event &event)
{
    if (event.type != evt_done() && event.type != evt_progress())
        return false;
    uint32_t id = (uint32_t)(intptr_t) event.user.data1;
    std::shared_ptr<Job> job;
    {
        std::unique_lock lock(mutex_);
        auto it = jobs_.find(id);
        if (it == jobs_.end())
            return true;
        job = it->second;
    }
    if (event.type == evt_progress()) {
        std::string line;
        {
            std::unique_lock lock(job->mutex);
            if (!job->progress.empty()) {
                line = job->progress.front();
                job->progress.pop_front();
            }
        }
        if (!line.empty() && job->on_progress)
            job->on_progress(line);
    }
    else {  // JOB_DONE
        JobResult result;
        std::function<void(const JobResult&)> on_done;
        {
            std::unique_lock lock(job->mutex);
            result = job->result;
            on_done = job->on_done;
        }
        {
            std::unique_lock lock(mutex_);
            jobs_.erase(id);
        }
        if (on_done)
            on_done(result);
    }
    return true;
}

bool Foyer::JobQueue::busy()
{
    std::unique_lock lock(mutex_);
    return !jobs_.empty();
}

static uint32_t job_event_base()
{
    static uint32_t base = SDL_RegisterEvents(2);
    return base;
}
uint32_t Foyer::JobQueue::evt_done() { return job_event_base(); }
uint32_t Foyer::JobQueue::evt_progress() { return job_event_base() + 1; }
