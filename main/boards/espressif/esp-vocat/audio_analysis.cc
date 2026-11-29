// AudioAnalysis provides DOA (direction-of-arrival) source following and beat
// detection for the robot base. It consumes the vendored audio_doa component
// (components/audio_doa -- upstream pins a stale esp-sr version) and the
// managed espfriends/beat_detection component; both are pulled into the build
// via the esp-vocat PRIV_REQUIRES block in main/CMakeLists.txt. The base
// control component (components/esp_vocat_base_control) is likewise vendored
// to fix its stale `driver` REQUIRES on IDF 6.x (needs esp_driver_uart +
// esp_driver_gpio + log explicitly).
#include "audio_analysis.h"
#include "audio_doa_app.h"
#include "application.h"
#include "board.h"
#include "audio_codec.h"
#include "display/emote_display.h"
#include "device_state.h"
#include <esp_log.h>
#include <cstring>
#include "vocat_base_control.h"
#include <arpa/inet.h>
#include <unistd.h>
#include <errno.h>
#include <wifi_station.h>
// TODO(target-2): ui_bridge (LVGL page manager) is migrated with the customer_ui
// suite; until then AudioAnalysis runs regardless of the active display page.

#define TAG "AudioAnalysis"

AudioAnalysis::AudioAnalysis() : beat_detection_handle_(nullptr), doa_app_handle_(nullptr)
{
}

AudioAnalysis::~AudioAnalysis()
{
    // Handles will be cleaned up by their respective components
}

void AudioAnalysis::Initialize()
{
    // AudioCodec* codec = Board::GetInstance().GetAudioCodec();
    // int channel_count = codec != nullptr ? codec->input_channels() : 1;
    // ESP_LOGI(TAG, "Initializing audio analysis with %d channels", channel_count);
    int channel_count = 2;

    beat_detection_cfg_t cfg = BEAT_DETECTION_DEFAULT_CFG();
    cfg.audio_cfg.channel = 2;    // 2 channels
    cfg.result_callback = BeatDetectionResultCallback;
    cfg.result_callback_ctx = this;
    cfg.flags.enable_psram = false;

    esp_err_t ret = beat_detection_init(&cfg, &beat_detection_handle_);
    if (ret != ESP_OK || beat_detection_handle_ == nullptr) {
        ESP_LOGE(TAG, "Failed to initialize beat detection: %d", ret);
    } else {
        ESP_LOGI(TAG, "Beat detection initialized successfully (channels: %d)", channel_count);
    }

    // Initialize audio DOA
    audio_doa_app_config_t doa_app_cfg = {
        .audio_doa_result_callback = DoaTrackerResultCallback,
        .audio_doa_result_callback_ctx = NULL,
    };
    ret = audio_doa_app_create(&doa_app_handle_, &doa_app_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to create audio DOA app");
    } else {
        ESP_LOGI(TAG, "Audio DOA app created successfully");
    }
}

void AudioAnalysis::BeatDetectionResultCallback(beat_detection_result_t result, void *ctx)
{
    AudioAnalysis* self = static_cast<AudioAnalysis*>(ctx);
    if (self == nullptr) {
        return;
    }

    if (self->mode_ == AudioAnalysisMode::BEAT_DETECTION && result == BEAT_DETECTED) {
        ESP_LOGI(TAG, "Beat detected (result=%d), triggering beat swing action", result);
        vocat_base_control_set_action(VOCAT_BASE_CMD_SET_ACTION_BEAT_SWING);

        Display* display = Board::GetInstance().GetDisplay();
        if (display != nullptr) {
            // InsertAnimDialog is a virtual on the Display base class, so we call
            // it polymorphically instead of downcasting (the build uses -fno-rtti).
            display->InsertAnimDialog("beat_swing", 8 * 1000); // 8 seconds animation
        }
    }
}

void AudioAnalysis::DoaTrackerResultCallback(float angle, void *ctx)
{
    ESP_LOGI(TAG, "Estimated direction: %.2f", angle);
    vocat_base_control_set_angle(angle);
}

void AudioAnalysis::Attach(AudioService& audio_service)
{
    // Subscribe to the raw multi-channel microphone tap. The upstream AudioService
    // exposes this before the AFE engine downmixes the input to mono, so DOA still
    // receives both microphone channels it needs for direction estimation.
    audio_service.SetAudioInputTap(
        [this](const int16_t* data, size_t samples, int channels, int /*sample_rate*/) {
            OnAudioDataProcessed(data, samples, channels);
        });

    // Drive DOA voice-activity detection from the engine's VAD callback.
    AudioServiceCallbacks callbacks{};
    callbacks.on_vad_change = [this](bool speaking) {
        OnVadStateChange(speaking);
    };
    audio_service.SetCallbacks(callbacks);
}

void AudioAnalysis::OnVadStateChange(bool speaking)
{
    if (speaking) {
        ESP_LOGD(TAG, "active");
        audio_doa_app_set_vad_detect(doa_app_handle_, true);
    } else {
        ESP_LOGD(TAG, "silence");
        audio_doa_app_set_vad_detect(doa_app_handle_, false);
    }
}

void AudioAnalysis::SetMode(AudioAnalysisMode mode)
{
    mode_ = mode;

    // Stop any existing animation dialog when mode changes. StopAnimDialog is
    // specific to EmoteDisplay (not on the Display base class), so downcast with
    // static_cast -- the build uses -fno-rtti, so dynamic_cast is unavailable.
    // Guarded by the same macro esp_vocat.cc uses to instantiate EmoteDisplay, so
    // the downcast is only compiled when the display really is an EmoteDisplay.
#if CONFIG_USE_EMOTE_MESSAGE_STYLE
    Display* display = Board::GetInstance().GetDisplay();
    if (display != nullptr) {
        static_cast<emote::EmoteDisplay*>(display)->StopAnimDialog();
    }
#endif
    ESP_LOGI(TAG, "Audio analysis mode set to: %d", static_cast<int>(mode));
}

void AudioAnalysis::OnAudioDataProcessed(const int16_t* audio_data, size_t samples, int channels)
{
    // TODO(target-2): restore the ui_bridge guard that only fed audio while the
    // emote "DUMMY" page was active, once ui_bridge is migrated.

    switch (mode_) {
    case AudioAnalysisMode::BEAT_DETECTION:
        // Feed to beat detection (interleaved multi-channel samples)
        if (beat_detection_handle_ != nullptr) {
            beat_detection_audio_buffer_t buffer = {
                .audio_buffer = (uint8_t *)audio_data,
                .bytes_size = samples * sizeof(int16_t),
            };
            beat_detection_data_write(beat_detection_handle_, buffer);
        }
        break;

    case AudioAnalysisMode::DOA_FOLLOW: {
        auto &app = Application::GetInstance();
        if (app.GetDeviceState() == kDeviceStateListening || app.GetDeviceState() == kDeviceStateIdle) {
            // Feed to audio DOA
            if (doa_app_handle_ != nullptr) {
                audio_doa_app_data_write(doa_app_handle_, (uint8_t *)audio_data, samples * sizeof(int16_t));
            }
        }
        break;
    }

    case AudioAnalysisMode::DISABLED:
    default:
        break;
    }
}
