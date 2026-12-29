#pragma once

#include <rflab/core/types.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rflab {

enum class LogLevel : int32_t {
    Debug = 0,
    Info = 1,
    Warn = 2,
    Error = 3,
    Safety = 4
};

[[nodiscard]] constexpr std::string_view log_level_to_string(LogLevel level) noexcept {
    switch (level) {
        case LogLevel::Debug:  return "DEBUG";
        case LogLevel::Info:   return "INFO";
        case LogLevel::Warn:   return "WARN";
        case LogLevel::Error:  return "ERROR";
        case LogLevel::Safety: return "SAFETY";
    }
    return "INFO";
}

struct LogEvent {
    int64_t timestamp_ms{0};
    LogLevel level{LogLevel::Info};
    std::string source;
    std::string message;
};

struct ProgressEvent {
    std::string step_name;
    size_t current{0};
    size_t total{0};
    double percent{0.0};
    std::string detail;
};

struct TelemetryEvent {
    double freq_hz{0.0};
    double pin_dbm{0.0};
    double pout_dbm{0.0};
    double gain_db{0.0};
    double pae_pct{0.0};
    double vds_v{0.0};
    double ids_a{0.0};
    double vgs_v{0.0};
    double igs_a{0.0};
};

class EventBus {
public:
    using SubscriptionId = uint64_t;
    using LogCallback = std::function<void(const LogEvent&)>;
    using ProgressCallback = std::function<void(const ProgressEvent&)>;
    using TelemetryCallback = std::function<void(const TelemetryEvent&)>;

    class ScopedSubscription {
    public:
        ScopedSubscription() noexcept = default;
        ScopedSubscription(EventBus* bus, SubscriptionId id) noexcept
            : bus_(bus), id_(id) {}

        ScopedSubscription(const ScopedSubscription&) = delete;
        ScopedSubscription& operator=(const ScopedSubscription&) = delete;

        ScopedSubscription(ScopedSubscription&& other) noexcept
            : bus_(std::exchange(other.bus_, nullptr)),
              id_(std::exchange(other.id_, 0)) {}

        ScopedSubscription& operator=(ScopedSubscription&& other) noexcept {
            if (this != &other) {
                reset();
                bus_ = std::exchange(other.bus_, nullptr);
                id_ = std::exchange(other.id_, 0);
            }
            return *this;
        }

        ~ScopedSubscription() {
            reset();
        }

        void reset() noexcept {
            if (bus_ != nullptr && id_ != 0) {
                bus_->unsubscribe(id_);
            }
            bus_ = nullptr;
            id_ = 0;
        }

        [[nodiscard]] SubscriptionId id() const noexcept { return id_; }
        [[nodiscard]] explicit operator bool() const noexcept { return bus_ != nullptr && id_ != 0; }

    private:
        EventBus* bus_{nullptr};
        SubscriptionId id_{0};
    };

    explicit EventBus(size_t max_log_history = 500) noexcept
        : max_log_history_(max_log_history) {}

    EventBus(const EventBus&) = delete;
    EventBus& operator=(const EventBus&) = delete;
    EventBus(EventBus&&) = delete;
    EventBus& operator=(EventBus&&) = delete;

    [[nodiscard]] SubscriptionId subscribe_log(LogCallback cb) {
        if (!cb) {
            return 0;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        const SubscriptionId id = next_id_++;
        log_listeners_.push_back(Listener<LogCallback>{id, std::move(cb)});
        return id;
    }

    [[nodiscard]] SubscriptionId subscribe_progress(ProgressCallback cb) {
        if (!cb) {
            return 0;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        const SubscriptionId id = next_id_++;
        progress_listeners_.push_back(Listener<ProgressCallback>{id, std::move(cb)});
        return id;
    }

    [[nodiscard]] SubscriptionId subscribe_telemetry(TelemetryCallback cb) {
        if (!cb) {
            return 0;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        const SubscriptionId id = next_id_++;
        telemetry_listeners_.push_back(Listener<TelemetryCallback>{id, std::move(cb)});
        return id;
    }

    [[nodiscard]] ScopedSubscription subscribe_log_scoped(LogCallback cb) {
        return ScopedSubscription(this, subscribe_log(std::move(cb)));
    }

    [[nodiscard]] ScopedSubscription subscribe_progress_scoped(ProgressCallback cb) {
        return ScopedSubscription(this, subscribe_progress(std::move(cb)));
    }

    [[nodiscard]] ScopedSubscription subscribe_telemetry_scoped(TelemetryCallback cb) {
        return ScopedSubscription(this, subscribe_telemetry(std::move(cb)));
    }

    bool unsubscribe(SubscriptionId id) noexcept {
        if (id == 0) {
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        return erase_listener(log_listeners_, id) ||
               erase_listener(progress_listeners_, id) ||
               erase_listener(telemetry_listeners_, id);
    }

    void unsubscribe_all() noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        log_listeners_.clear();
        progress_listeners_.clear();
        telemetry_listeners_.clear();
    }

    void publish(const LogEvent& event) {
        LogEvent stamped = event;
        if (stamped.timestamp_ms == 0) {
            stamped.timestamp_ms = current_timestamp_ms();
        }

        std::vector<LogCallback> callbacks;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (max_log_history_ > 0) {
                log_history_.push_back(stamped);
                while (log_history_.size() > max_log_history_) {
                    log_history_.pop_front();
                }
            }
            callbacks.reserve(log_listeners_.size());
            for (const auto& entry : log_listeners_) {
                callbacks.push_back(entry.callback);
            }
        }

        for (const auto& cb : callbacks) {
            try {
                cb(stamped);
            } catch (...) {
            }
        }
    }

    void log(LogLevel level, std::string source, std::string message) {
        publish(LogEvent{current_timestamp_ms(), level, std::move(source), std::move(message)});
    }

    void publish(const ProgressEvent& event) {
        std::vector<ProgressCallback> callbacks;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            latest_progress_ = event;
            callbacks.reserve(progress_listeners_.size());
            for (const auto& entry : progress_listeners_) {
                callbacks.push_back(entry.callback);
            }
        }

        for (const auto& cb : callbacks) {
            try {
                cb(event);
            } catch (...) {
            }
        }
    }

    void publish(const TelemetryEvent& event) {
        std::vector<TelemetryCallback> callbacks;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            latest_telemetry_ = event;
            callbacks.reserve(telemetry_listeners_.size());
            for (const auto& entry : telemetry_listeners_) {
                callbacks.push_back(entry.callback);
            }
        }

        for (const auto& cb : callbacks) {
            try {
                cb(event);
            } catch (...) {
            }
        }
    }

    [[nodiscard]] std::vector<LogEvent> recent_logs(size_t max_count = 0) const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (max_count == 0 || max_count >= log_history_.size()) {
            return {log_history_.begin(), log_history_.end()};
        }
        const auto start = log_history_.end() - static_cast<std::ptrdiff_t>(max_count);
        return {start, log_history_.end()};
    }

    void clear_logs() {
        std::lock_guard<std::mutex> lock(mutex_);
        log_history_.clear();
    }

    [[nodiscard]] size_t log_history_size() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return log_history_.size();
    }

    [[nodiscard]] size_t log_history_capacity() const noexcept {
        return max_log_history_;
    }

    [[nodiscard]] std::optional<ProgressEvent> latest_progress() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return latest_progress_;
    }

    [[nodiscard]] std::optional<TelemetryEvent> latest_telemetry() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return latest_telemetry_;
    }

private:
    template <typename Callback>
    struct Listener {
        SubscriptionId id{0};
        Callback callback;
    };

    template <typename Callback>
    static bool erase_listener(std::vector<Listener<Callback>>& listeners, SubscriptionId id) noexcept {
        const auto it = std::find_if(
            listeners.begin(), listeners.end(),
            [id](const Listener<Callback>& item) noexcept { return item.id == id; });
        if (it == listeners.end()) {
            return false;
        }
        listeners.erase(it);
        return true;
    }

    mutable std::mutex mutex_;
    SubscriptionId next_id_{1};
    size_t max_log_history_{500};
    std::deque<LogEvent> log_history_;
    std::vector<Listener<LogCallback>> log_listeners_;
    std::vector<Listener<ProgressCallback>> progress_listeners_;
    std::vector<Listener<TelemetryCallback>> telemetry_listeners_;
    std::optional<ProgressEvent> latest_progress_;
    std::optional<TelemetryEvent> latest_telemetry_;
};

} // namespace rflab
