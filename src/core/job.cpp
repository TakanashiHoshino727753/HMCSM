#include "core/job.h"

#include <algorithm>
#include <utility>

#include "core/common.h"

namespace hmcsm {

json::Value Job::to_json() const {
  json::Value value = json::Value::object();
  value.set("id", json::Value(id));
  value.set("type", json::Value(type));
  value.set("target", json::Value(target));
  value.set("status", json::Value(status));
  value.set("progress", json::Value(progress));
  value.set("step", json::Value(step));
  value.set("error", json::Value(error));
  value.set("result", result);
  value.set("priority", json::Value(priority));
  value.set("cancellable", json::Value(cancellable));
  value.set("idempotency_key", json::Value(idempotency_key));
  value.set("created_at", json::Value(created_at));
  value.set("started_at", json::Value(started_at));
  value.set("finished_at", json::Value(finished_at));
  return value;
}

void JobContext::check_cancel() const {
  if (state_->canceled.load()) throw Canceled();
}

void JobContext::progress(double fraction, const std::string& step) {
  center_.update_progress(*state_, fraction, step);
}

void JobContext::set_result(json::Value result) {
  center_.set_result(*state_, std::move(result));
}

JobCenter::JobCenter(Storage& storage, Logger& logger, EventBus& bus)
    : storage_(storage), logger_(logger), bus_(bus) {
  // 重启后无法续跑的排队 / 运行任务统一标记失败，避免前端误以为仍在执行。
  storage_.mark_interrupted_jobs("interrupted by kernel restart");
  for (size_t i = 0; i < kWorkerCount; ++i) {
    workers_.emplace_back([this] { worker_loop(); });
  }
}

JobCenter::~JobCenter() { shutdown(); }

json::Value JobCenter::submit(const std::string& type,
                              const std::string& target,
                              const std::string& idempotency_key, int priority,
                              JobRunner runner) {
  if (type.empty()) {
    throw_error(kErrInvalidArgument, "job type is required");
  }
  if (!runner) {
    throw_error(kErrInvalidArgument, "job runner is required");
  }
  if (!idempotency_key.empty()) {
    if (const auto existing = storage_.find_job_by_idempotency(idempotency_key);
        existing.has_value()) {
      return *existing;
    }
  }

  auto state = std::make_shared<JobState>();
  state->runner = std::move(runner);
  state->job.id = generate_id("job");
  state->job.type = type;
  state->job.target = target;
  state->job.idempotency_key = idempotency_key;
  state->job.priority = priority;
  state->job.created_at = now_ms();
  state->job.status = "queued";

  json::Value snapshot;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (!idempotency_key.empty()) {
      const auto it = idempotency_.find(idempotency_key);
      if (it != idempotency_.end()) {
        const auto existing = jobs_.find(it->second);
        if (existing != jobs_.end()) return existing->second->job.to_json();
      }
    }
    jobs_.emplace(state->job.id, state);
    if (!idempotency_key.empty()) {
      idempotency_.emplace(idempotency_key, state->job.id);
    }
    pending_.push_back(state);
    persist_locked(state->job);
    snapshot = state->job.to_json();
  }
  cv_.notify_one();
  publish_event("job.submitted", state->job);
  logger_.log(LogLevel::Info, "job", "job submitted", [&] {
    json::Value fields = json::Value::object();
    fields.set("job_id", json::Value(state->job.id));
    fields.set("type", json::Value(type));
    fields.set("target", json::Value(target));
    return fields;
  }());
  return snapshot;
}

json::Value JobCenter::get(const std::string& id) {
  {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = jobs_.find(id);
    if (it != jobs_.end()) return it->second->job.to_json();
  }
  const auto persisted = storage_.get_job(id);
  if (!persisted.has_value()) {
    throw_error(kErrNotFound, "job not found: " + id);
  }
  return *persisted;
}

json::Value JobCenter::list() {
  const auto stored = storage_.list_jobs(200);
  std::unordered_map<std::string, json::Value> merged;
  for (const auto& item : stored) {
    const std::string id = item.get_string("id");
    if (!id.empty()) merged[id] = item;
  }
  {
    std::lock_guard<std::mutex> lock(mu_);
    for (const auto& [id, state] : jobs_) {
      merged[id] = state->job.to_json();
    }
  }
  std::vector<json::Value> values;
  values.reserve(merged.size());
  for (auto& [id, value] : merged) values.push_back(std::move(value));
  std::sort(values.begin(), values.end(), [](const json::Value& a,
                                             const json::Value& b) {
    return a.get_int("created_at") > b.get_int("created_at");
  });
  json::Value array = json::Value::array();
  for (auto& value : values) array.push_back(std::move(value));
  return array;
}

bool JobCenter::cancel(const std::string& id) {
  bool publish = false;
  {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = jobs_.find(id);
    if (it == jobs_.end()) return false;
    auto state = it->second;
    if (state->terminal) return false;
    state->canceled.store(true);
    if (state->job.status == "queued") {
      pending_.erase(
          std::remove_if(pending_.begin(), pending_.end(),
                         [&](const std::shared_ptr<JobState>& queued) {
                           return queued->job.id == id;
                         }),
          pending_.end());
      state->terminal = true;
      state->job.status = "canceled";
      state->job.error = "canceled";
      state->job.finished_at = now_ms();
      persist_locked(state->job);
      publish = true;
    }
  }
  if (publish) {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = jobs_.find(id);
    if (it != jobs_.end()) publish_event("job.canceled", it->second->job);
  }
  cv_.notify_all();
  return true;
}

void JobCenter::shutdown() {
  std::vector<Job> canceled_jobs;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (stopping_) return;
    stopping_ = true;
    for (auto& state : pending_) {
      if (state->terminal) continue;
      state->canceled.store(true);
      state->terminal = true;
      state->job.status = "canceled";
      state->job.error = "canceled by shutdown";
      state->job.finished_at = now_ms();
      persist_locked(state->job);
      canceled_jobs.push_back(state->job);
    }
    pending_.clear();
    for (auto& [id, state] : jobs_) {
      if (!state->terminal) state->canceled.store(true);
    }
  }
  for (const auto& job : canceled_jobs) publish_event("job.canceled", job);
  cv_.notify_all();
  for (auto& worker : workers_) {
    if (worker.joinable()) worker.join();
  }
  workers_.clear();
}

size_t JobCenter::active_count() const {
  std::lock_guard<std::mutex> lock(mu_);
  size_t count = 0;
  for (const auto& [id, state] : jobs_) {
    if (!state->terminal) ++count;
  }
  return count;
}

void JobCenter::update_progress(JobState& state, double fraction,
                                const std::string& step) {
  Job snapshot;
  bool should_publish = false;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (state.terminal) return;
    if (fraction < 0.0) fraction = 0.0;
    if (fraction > 1.0) fraction = 1.0;
    const bool step_changed = !step.empty() && step != state.job.step;
    if (fraction <= state.job.progress && !step_changed) return;
    state.job.progress = std::max(state.job.progress, fraction);
    if (!step.empty()) state.job.step = step;
    const bool persist =
        fraction >= 1.0 || step_changed ||
        fraction - state.persisted_progress >= 0.05 ||
        state.persisted_progress < 0.0;
    if (persist) {
      state.persisted_progress = fraction;
      state.persisted_step = state.job.step;
      persist_locked(state.job);
    }
    snapshot = state.job;
    should_publish = true;
  }
  if (should_publish) publish_event("job.progress", snapshot);
}

void JobCenter::set_result(JobState& state, json::Value result) {
  std::lock_guard<std::mutex> lock(mu_);
  if (state.terminal) return;
  state.job.result = std::move(result);
}

void JobCenter::persist_locked(const Job& job) {
  storage_.save_job(job.id, job.type, job.target, job.status,
                    job.idempotency_key, job.to_json());
}

void JobCenter::publish_event(const std::string& type, const Job& job) {
  Event event;
  event.type = type;
  event.instance_id = job.target;
  event.level = job.status == "failed" ? "error"
                : job.status == "canceled" ? "warn"
                                           : "info";
  event.payload = job.to_json();
  bus_.publish(std::move(event));
}

bool JobCenter::runnable_locked(const Job& job) const {
  if (job.target.empty()) return true;
  const auto it = running_by_target_.find(job.target);
  return it == running_by_target_.end() || it->second <= 0;
}

void JobCenter::worker_loop() {
  while (true) {
    std::shared_ptr<JobState> state;
    {
      std::unique_lock<std::mutex> lock(mu_);
      cv_.wait(lock, [&] {
        if (stopping_) return true;
        for (const auto& queued : pending_) {
          if (runnable_locked(queued->job)) return true;
        }
        return false;
      });
      if (stopping_) break;
      size_t best = pending_.size();
      for (size_t i = 0; i < pending_.size(); ++i) {
        if (!runnable_locked(pending_[i]->job)) continue;
        if (best == pending_.size() ||
            pending_[i]->job.priority > pending_[best]->job.priority) {
          best = i;
        }
      }
      if (best == pending_.size()) continue;
      state = pending_[best];
      pending_.erase(pending_.begin() + static_cast<std::ptrdiff_t>(best));
      if (state->terminal) continue;
      state->job.status = "running";
      state->job.started_at = now_ms();
      if (!state->job.target.empty()) {
        ++running_by_target_[state->job.target];
      }
      persist_locked(state->job);
    }

    publish_event("job.started", state->job);

    bool canceled = false;
    bool succeeded = true;
    std::string error;
    try {
      JobContext context(*this, state);
      state->runner(context);
    } catch (const Canceled&) {
      canceled = true;
      succeeded = false;
    } catch (const std::exception& failure) {
      succeeded = false;
      error = failure.what();
    } catch (...) {
      succeeded = false;
      error = "unknown job error";
    }

    Job finished;
    {
      std::lock_guard<std::mutex> lock(mu_);
      Job& job = state->job;
      if (!job.target.empty()) {
        const auto it = running_by_target_.find(job.target);
        if (it != running_by_target_.end()) {
          if (--it->second <= 0) running_by_target_.erase(it);
        }
      }
      state->terminal = true;
      if (canceled || state->canceled.load()) {
        job.status = "canceled";
        job.error = "canceled";
      } else if (!succeeded) {
        job.status = "failed";
        job.error = error;
      } else {
        job.status = "succeeded";
        job.progress = 1.0;
      }
      job.finished_at = now_ms();
      persist_locked(job);
      finished = job;
    }
    publish_event(finished.status == "failed"   ? "job.failed"
                  : finished.status == "canceled" ? "job.canceled"
                                                  : "job.succeeded",
                  finished);
    if (finished.status == "failed") {
      logger_.log(LogLevel::Error, "job", "job failed", [&] {
        json::Value fields = json::Value::object();
        fields.set("job_id", json::Value(finished.id));
        fields.set("type", json::Value(finished.type));
        fields.set("target", json::Value(finished.target));
        fields.set("error", json::Value(finished.error));
        return fields;
      }());
    }
    cv_.notify_all();
  }
}

}  // namespace hmcsm
