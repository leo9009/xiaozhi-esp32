#ifndef ESP_VOCAT_ALARM_CORE_H
#define ESP_VOCAT_ALARM_CORE_H

#include <cstdint>

/**
 * @file alarm_core.h
 * @brief 番茄钟 / 睡眠定时 / 木鱼计数的纯业务内核（无 LVGL 依赖）。
 *
 * 这是把源仓库 A（esp-vocat example）customer_ui 里的计时逻辑从 lv_timer +
 * LVGL canvas 中剥离出来的结果。A 的实现把 remaining_seconds / state 寄生在
 * 页面静态结构体、倒计时跑在 lv_timer 回调里，无法脱离 LVGL 复用；本模块用
 * esp_timer 还原同样的状态机语义，到点提示走 B 现有的 emote 表情栈
 * （EmoteDisplay），不依赖任何 LVGL 组件，因此可以在没有 LVGL 叠加层的
 * esp-vocat 板上独立工作。
 *
 * TODO(target-2-lvgl): 图形化表盘 / 进度环 / 木鱼动画待 LVGL 叠加层
 * （esp_lvgl_adapter + customer_ui）就绪后接入，届时本内核的
 * GetPomodoroRemainingSeconds()/GetPomodoroState() 可直接驱动 UI。
 */
class AlarmCore {
public:
    // 番茄钟状态机，与 A 的 pomodoro_state_t 一一对应。
    enum class PomodoroState : int {
        kRunning = 0,  // TIMER_STATE_RUNNING
        kEnd     = 1,  // TIMER_STATE_END
        kPaused  = 2,  // TIMER_STATE_PAUSED
    };

    // 到点来源页，决定贪睡行为（还原 A 的 origin_page 语义）。
    enum class TimeUpOrigin : int {
        kNone     = 0,
        kPomodoro = 1,  // PAGE_POMODORO
        kSleep    = 2,  // PAGE_SLEEP
    };

    static constexpr int32_t kTimerMaxSeconds = 60 * 60;  // TIMER_MAX_SECONDS
    static constexpr int32_t kSnoozeMinutes   = 5;        // 贪睡时长

    AlarmCore();
    ~AlarmCore();

    // ---- 番茄钟 ----
    // 配置时长并立即开始倒计时（还原 alarm_start_pomodoro）。
    void StartPomodoro(int32_t minutes);
    // 暂停（RUNNING -> PAUSED）。已在暂停/结束态时返回 false。
    bool PausePomodoro();
    // 恢复（PAUSED -> RUNNING）。非暂停态返回 false。
    bool ResumePomodoro();
    // 停止并复位到 END 态（内部用于到点/重置）。
    void StopPomodoro();

    int32_t GetPomodoroRemainingSeconds() const { return pomodoro_remaining_; }
    PomodoroState GetPomodoroState() const { return pomodoro_state_; }

    // ---- 睡眠定时 ----
    // 设置睡眠结束时刻（墙钟时分）并开始，到点提示（还原 alarm_start_sleep）。
    void StartSleep(int32_t end_hour, int32_t end_min);
    // 只更新结束时刻，不改变运行状态（还原 alarm_set_sleep_end_time）。
    void SetSleepEndTime(int32_t end_hour, int32_t end_min);
    // 取当前结束时刻（还原 alarm_get_sleep_end_time）。
    bool GetSleepEndTime(int32_t* out_hour, int32_t* out_min) const;

    // ---- 到点 / 贪睡 ----
    // 到点贪睡（还原 alarm_time_up_snooze）：
    //   SLEEP 来源 -> 结束时刻延后 kSnoozeMinutes；
    //   POMODORO 来源 -> 新起一个 kSnoozeMinutes 的番茄钟。
    bool TimeUpSnooze();
    TimeUpOrigin GetTimeUpOrigin() const { return time_up_origin_; }

    // ---- 木鱼 ----
    // 木鱼点击的计数内核（还原 gongde_sum_value 累加）。图形动画见 TODO。
    int64_t MuyuClick();
    int64_t GetMuyuMerit() const { return muyu_merit_; }

private:
    static void PomodoroTickCb(void* arg);
    static void SleepFireCb(void* arg);
    void OnPomodoroTick();
    void OnSleepFire();
    // 到点提示：走 emote 表情栈（EmoteDisplay），不依赖 LVGL。
    void NotifyTimeUp(const char* emoji, const char* message);
    // 确保番茄钟 esp_timer 已创建（惰性创建，避免构造期依赖定时器子系统）。
    bool EnsurePomodoroTimer();
    bool EnsureSleepTimer();

    // 番茄钟状态（对应 A 的 s_pomodoro_ui.remaining_seconds / state）。
    int32_t pomodoro_remaining_ = 0;
    PomodoroState pomodoro_state_ = PomodoroState::kEnd;
    void* pomodoro_timer_ = nullptr;  // esp_timer_handle_t，用 void* 避免 include 泄漏

    // 睡眠定时（对应 A 的 s_sleep_end_hour/min + origin）。
    int32_t sleep_end_hour_ = 8;
    int32_t sleep_end_min_ = 0;
    TimeUpOrigin time_up_origin_ = TimeUpOrigin::kNone;
    bool sleep_active_ = false;
    void* sleep_timer_ = nullptr;

    // 木鱼功德计数（对应 A 的 gongde_sum_value）。
    int64_t muyu_merit_ = 0;
};

#endif  // ESP_VOCAT_ALARM_CORE_H
