#include "alarm_core.h"

#include <esp_log.h>
#include <esp_timer.h>

#include <algorithm>
#include <ctime>

// alarm_core 故意不 include 任何 LVGL / esp_lvgl_port / esp_lv_adapter 头：
// 它要在没有 LVGL 叠加层的 esp-vocat 板上独立编译运行（目标2 路线3 第一步）。
// 到点提示走 B 现有的 emote 表情栈（EmoteDisplay），通过 Display 基类多态调用。
#include "board.h"
#include "display/display.h"
#include "display/emote_display.h"

static const char* TAG = "alarm_core";

using PomodoroState = AlarmCore::PomodoroState;
using TimeUpOrigin = AlarmCore::TimeUpOrigin;

AlarmCore::AlarmCore() {
    ESP_LOGI(TAG, "AlarmCore created (no LVGL)");
}

AlarmCore::~AlarmCore() {
    if (pomodoro_timer_ != nullptr) {
        esp_timer_stop(static_cast<esp_timer_handle_t>(pomodoro_timer_));
        esp_timer_delete(static_cast<esp_timer_handle_t>(pomodoro_timer_));
        pomodoro_timer_ = nullptr;
    }
    if (sleep_timer_ != nullptr) {
        esp_timer_stop(static_cast<esp_timer_handle_t>(sleep_timer_));
        esp_timer_delete(static_cast<esp_timer_handle_t>(sleep_timer_));
        sleep_timer_ = nullptr;
    }
}

bool AlarmCore::EnsurePomodoroTimer() {
    if (pomodoro_timer_ != nullptr) {
        return true;
    }
    const esp_timer_create_args_t args = {
        .callback = &AlarmCore::PomodoroTickCb,
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "alarm_pomo",
        .skip_unhandled_events = true,
    };
    esp_timer_handle_t handle = nullptr;
    if (esp_timer_create(&args, &handle) != ESP_OK) {
        ESP_LOGE(TAG, "create pomodoro timer failed");
        return false;
    }
    pomodoro_timer_ = handle;
    return true;
}

bool AlarmCore::EnsureSleepTimer() {
    if (sleep_timer_ != nullptr) {
        return true;
    }
    const esp_timer_create_args_t args = {
        .callback = &AlarmCore::SleepFireCb,
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "alarm_sleep",
        .skip_unhandled_events = true,
    };
    esp_timer_handle_t handle = nullptr;
    if (esp_timer_create(&args, &handle) != ESP_OK) {
        ESP_LOGE(TAG, "create sleep timer failed");
        return false;
    }
    sleep_timer_ = handle;
    return true;
}

// ---- 番茄钟 ----

void AlarmCore::StartPomodoro(int32_t minutes) {
    if (!EnsurePomodoroTimer()) {
        return;
    }
    if (minutes <= 0) {
        minutes = 1;
    }
    int64_t seconds = static_cast<int64_t>(minutes) * 60;
    if (seconds > kTimerMaxSeconds) {
        seconds = kTimerMaxSeconds;  // 还原 A 的 TIMER_MAX_SECONDS 上限
    }
    pomodoro_remaining_ = static_cast<int32_t>(seconds);
    pomodoro_state_ = PomodoroState::kRunning;

    // 一秒一 tick（还原 A 的 TIMER_UPDATE_PERIOD_MS = 1000）。
    esp_timer_stop(static_cast<esp_timer_handle_t>(pomodoro_timer_));
    esp_timer_start_periodic(static_cast<esp_timer_handle_t>(pomodoro_timer_),
                             1000LL * 1000LL);
    ESP_LOGI(TAG, "Pomodoro started: %d min (%lld s)", minutes,
             static_cast<long long>(seconds));
}

bool AlarmCore::PausePomodoro() {
    if (pomodoro_state_ != PomodoroState::kRunning) {
        return false;
    }
    if (pomodoro_timer_ != nullptr) {
        esp_timer_stop(static_cast<esp_timer_handle_t>(pomodoro_timer_));
    }
    pomodoro_state_ = PomodoroState::kPaused;
    ESP_LOGI(TAG, "Pomodoro paused at %d s", pomodoro_remaining_);
    return true;
}

bool AlarmCore::ResumePomodoro() {
    if (pomodoro_state_ != PomodoroState::kPaused || pomodoro_remaining_ <= 0) {
        return false;
    }
    if (!EnsurePomodoroTimer()) {
        return false;
    }
    pomodoro_state_ = PomodoroState::kRunning;
    esp_timer_start_periodic(static_cast<esp_timer_handle_t>(pomodoro_timer_),
                             1000LL * 1000LL);
    ESP_LOGI(TAG, "Pomodoro resumed at %d s", pomodoro_remaining_);
    return true;
}

void AlarmCore::StopPomodoro() {
    if (pomodoro_timer_ != nullptr) {
        esp_timer_stop(static_cast<esp_timer_handle_t>(pomodoro_timer_));
    }
    pomodoro_remaining_ = 0;
    pomodoro_state_ = PomodoroState::kEnd;
}

void AlarmCore::PomodoroTickCb(void* arg) {
    static_cast<AlarmCore*>(arg)->OnPomodoroTick();
}

void AlarmCore::OnPomodoroTick() {
    if (pomodoro_state_ != PomodoroState::kRunning) {
        return;
    }
    if (pomodoro_remaining_ > 0) {
        --pomodoro_remaining_;
    }
    if (pomodoro_remaining_ <= 0) {
        // 到点（还原 A：set_state(END) + set_origin(PAGE_POMODORO)）。
        pomodoro_remaining_ = 0;
        pomodoro_state_ = PomodoroState::kEnd;
        time_up_origin_ = TimeUpOrigin::kPomodoro;
        if (pomodoro_timer_ != nullptr) {
            esp_timer_stop(static_cast<esp_timer_handle_t>(pomodoro_timer_));
        }
        ESP_LOGI(TAG, "Pomodoro time up");
        NotifyTimeUp("neutral", "番茄钟时间到！");
    }
}

// ---- 睡眠定时 ----

void AlarmCore::StartSleep(int32_t end_hour, int32_t end_min) {
    SetSleepEndTime(end_hour, end_min);
    if (!EnsureSleepTimer()) {
        return;
    }
    sleep_active_ = true;
    // 计算从现在到结束时刻的秒数（墙钟，跨天则按次日算），一次性触发。
    time_t now = time(nullptr);
    struct tm now_tm;
    localtime_r(&now, &now_tm);
    int32_t now_sec = now_tm.tm_hour * 3600 + now_tm.tm_min * 60 + now_tm.tm_sec;
    int32_t end_sec = sleep_end_hour_ * 3600 + sleep_end_min_ * 60;
    int64_t delta = static_cast<int64_t>(end_sec) - now_sec;
    if (delta <= 0) {
        delta += 24 * 3600;  // 结束时刻已过，按次日
    }
    esp_timer_stop(static_cast<esp_timer_handle_t>(sleep_timer_));
    esp_timer_start_once(static_cast<esp_timer_handle_t>(sleep_timer_),
                         delta * 1000LL * 1000LL);
    ESP_LOGI(TAG, "Sleep timer started, end %02d:%02d (in %lld s)",
             sleep_end_hour_, sleep_end_min_, static_cast<long long>(delta));
}

void AlarmCore::SetSleepEndTime(int32_t end_hour, int32_t end_min) {
    if (end_hour < 0 || end_hour >= 24) {
        end_hour = 8;  // 还原 A 的 DEFAULT_END_HOUR
    }
    if (end_min < 0 || end_min >= 60) {
        end_min = 0;
    }
    sleep_end_hour_ = end_hour;
    sleep_end_min_ = end_min;
}

bool AlarmCore::GetSleepEndTime(int32_t* out_hour, int32_t* out_min) const {
    if (out_hour != nullptr) {
        *out_hour = sleep_end_hour_;
    }
    if (out_min != nullptr) {
        *out_min = sleep_end_min_;
    }
    return true;
}

void AlarmCore::SleepFireCb(void* arg) {
    static_cast<AlarmCore*>(arg)->OnSleepFire();
}

void AlarmCore::OnSleepFire() {
    if (!sleep_active_) {
        return;
    }
    sleep_active_ = false;
    time_up_origin_ = TimeUpOrigin::kSleep;  // 还原 A：set_origin(PAGE_SLEEP)
    ESP_LOGI(TAG, "Sleep timer time up");
    NotifyTimeUp("sleepy", "睡眠定时时间到！");
}

// ---- 到点 / 贪睡 ----

bool AlarmCore::TimeUpSnooze() {
    // 还原 A 的 alarm_time_up_snooze_impl：按 origin 分流，用后清空 origin。
    switch (time_up_origin_) {
        case TimeUpOrigin::kSleep:
            // 结束时刻延后 5 分钟（跨天则回绕）。
            {
                int32_t total = sleep_end_hour_ * 60 + sleep_end_min_ + kSnoozeMinutes;
                total %= 24 * 60;
                sleep_end_hour_ = total / 60;
                sleep_end_min_ = total % 60;
                StartSleep(sleep_end_hour_, sleep_end_min_);
            }
            time_up_origin_ = TimeUpOrigin::kNone;
            ESP_LOGI(TAG, "Sleep snoozed by %d min -> %02d:%02d", kSnoozeMinutes,
                     sleep_end_hour_, sleep_end_min_);
            return true;
        case TimeUpOrigin::kPomodoro:
            // 新起一个 5 分钟番茄钟。
            StartPomodoro(kSnoozeMinutes);
            time_up_origin_ = TimeUpOrigin::kNone;
            ESP_LOGI(TAG, "Pomodoro snoozed: new %d min", kSnoozeMinutes);
            return true;
        default:
            return false;
    }
}

// ---- 木鱼 ----

int64_t AlarmCore::MuyuClick() {
    // 还原 A 的 gongde_sum_value 累加内核。
    ++muyu_merit_;
    // TODO(target-2-lvgl): 图形化木鱼动画待 LVGL 叠加层就绪后接入。
    return muyu_merit_;
}

// ---- 到点提示 ----

void AlarmCore::NotifyTimeUp(const char* emoji, const char* message) {
    // 通过 Board 单例拿 Display*（完整类型，来自 board.h）。
    Display* display = Board::GetInstance().GetDisplay();
    if (display == nullptr) {
        ESP_LOGW(TAG, "NotifyTimeUp: display is nullptr");
        return;
    }
    // ShowNotification 是 Display 基类虚方法，直接多态调用，无需向下转型。
    display->ShowNotification(message, 4000);
    // SetEmotion 也是基类虚方法。
    display->SetEmotion(emoji);
}
