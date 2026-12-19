// https://docs.espressif.com/projects/esp-idf/en/v4.4.6/esp32/api-guides/memory-types.html
// https://docs.espressif.com/projects/esp-idf/en/v4.4.6/esp32/api-guides/performance/ram-usage.html
// https://docs.espressif.com/projects/esp-idf/en/v4.4.6/esp32/api-guides/performance/size.html

#pragma once

#include <mutex>
#include <functional>
#include <cstdint>
#include <atomic>
#include <cmath>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "driver/i2s.h"
#include "esp_intr_alloc.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#include "edge-impulse-sdk/classifier/ei_run_classifier.h"

// HW-906CD / INMP441 wiring for classic ESP32 (ESP32-D0WDQ6).
#ifndef AUDIO_I2S_BCK_PIN
#define AUDIO_I2S_BCK_PIN 26
#endif
#ifndef AUDIO_I2S_WS_PIN
#define AUDIO_I2S_WS_PIN 25
#endif
#ifndef AUDIO_I2S_DATA_PIN
#define AUDIO_I2S_DATA_PIN 32
#endif

namespace app
{

    class AppAudio
    {
    private:
        static constexpr const char *TAG{"AppAudio"};
        static constexpr int CRYING_IDX{0};
        static constexpr int NOISE_IDX{1};
        static constexpr float CRYING_WINDOW_THRESHOLD{0.88f};
        static constexpr float CRYING_AVERAGE_THRESHOLD{0.85f};
        static constexpr int REQUIRED_CRY_WINDOWS{3};
        static constexpr int HISTORY_WINDOW_COUNT{4};
        static constexpr int REQUIRED_QUIET_WINDOWS{5};
        static constexpr int RAIN_FILTER_BLOCK_COUNT{8};
        static constexpr int RAIN_FILTER_BLOCK_SIZE{2000};
        static constexpr float MIN_WINDOW_RMS{400.0f};
        static constexpr float MIN_CREST_FACTOR{3.6f};
        static constexpr float MIN_ENVELOPE_MODULATION{1.8f};
        static constexpr uint32_t MQTT_SETTLE_DELAY_MS{15000};
        inline static bool s_cry_active{false};
        inline static int s_quiet_windows{0};
        inline static float s_cry_hist[HISTORY_WINDOW_COUNT]{};
        inline static int s_cry_hist_index{0};
        inline static int s_cry_hist_count{0};

        static constexpr int AUDIO_BUFFER_SIZE{EI_CLASSIFIER_RAW_SAMPLE_COUNT};
        static constexpr int AUDIO_WINDOW_ADVANCE_SAMPLES{AUDIO_BUFFER_SIZE / 2};
        static constexpr int I2S_READ_BUFFER_SAMPLES{256};
        int16_t *m_audio_buffer{nullptr};
        int16_t *m_inference_buffer{nullptr};
        int m_audio_buffer_ptr{0};
        int m_samples_captured{0};
        uint32_t m_samples_since_last_inference{0};
        std::mutex m_audio_buffer_mutex;

        static constexpr int ACTION_TASK_BUFF_SIZE{4 * 1024};
        inline static uint8_t m_action_task_buffer[ACTION_TASK_BUFF_SIZE];
        inline static StaticTask_t m_action_task_data;

        static constexpr int FEED_TASK_BUFF_SIZE{4 * 1024};
        inline static uint8_t m_feed_task_buffer[FEED_TASK_BUFF_SIZE];
        inline static StaticTask_t m_feed_task_data;

        std::function<void(bool)> m_crying_fn;
        std::atomic<bool> m_mqtt_connected{false};

        void initI2S()
        {
            i2s_config_t i2s_config = {};
            i2s_config.mode = static_cast<i2s_mode_t>(I2S_MODE_MASTER | I2S_MODE_RX);
            i2s_config.sample_rate = 16000;
            i2s_config.bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT;
            i2s_config.channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT;
            i2s_config.communication_format = I2S_COMM_FORMAT_STAND_I2S;
            i2s_config.intr_alloc_flags = ESP_INTR_FLAG_LEVEL1;
            i2s_config.dma_buf_count = 4;
            i2s_config.dma_buf_len = I2S_READ_BUFFER_SAMPLES;
            i2s_config.use_apll = false;

            i2s_pin_config_t pin_config = {};
            pin_config.bck_io_num = AUDIO_I2S_BCK_PIN;
            pin_config.ws_io_num = AUDIO_I2S_WS_PIN;
            pin_config.data_out_num = I2S_PIN_NO_CHANGE;
            pin_config.data_in_num = AUDIO_I2S_DATA_PIN;

            ESP_ERROR_CHECK(i2s_driver_install(I2S_NUM_0, &i2s_config, 0, nullptr));
            ESP_ERROR_CHECK(i2s_set_pin(I2S_NUM_0, &pin_config));
        }

        bool allocateAudioBuffers()
        {
            constexpr uint32_t INTERNAL_8BIT_CAPS{MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT};
            const size_t requested_bytes = EI_CLASSIFIER_RAW_SAMPLE_COUNT * sizeof(int16_t);

            m_audio_buffer = static_cast<int16_t *>(heap_caps_malloc(requested_bytes, INTERNAL_8BIT_CAPS));
            if (m_audio_buffer == nullptr)
            {
                const size_t largest_block = heap_caps_get_largest_free_block(INTERNAL_8BIT_CAPS);
                ESP_LOGW(TAG, "Audio ring allocation failed: requested=%u bytes, largest contiguous internal block=%u bytes",
                         static_cast<unsigned int>(requested_bytes), static_cast<unsigned int>(largest_block));
                return false;
            }

            m_inference_buffer = static_cast<int16_t *>(heap_caps_malloc(requested_bytes, INTERNAL_8BIT_CAPS));
            if (m_inference_buffer == nullptr)
            {
                const size_t largest_block = heap_caps_get_largest_free_block(INTERNAL_8BIT_CAPS);
                ESP_LOGW(TAG, "Inference window allocation failed: requested=%u bytes, largest contiguous internal block=%u bytes",
                         static_cast<unsigned int>(requested_bytes), static_cast<unsigned int>(largest_block));
                heap_caps_free(m_audio_buffer);
                m_audio_buffer = nullptr;
                return false;
            }

            return true;
        }

        static int16_t convertI2SSample(int32_t raw32)
        {
            int32_t shifted = raw32 >> 14;
            if (shifted > 32767)
            {
                shifted = 32767;
            }
            else if (shifted < -32768)
            {
                shifted = -32768;
            }
            return static_cast<int16_t>(shifted);
        }

        static void feedTask(void *arg);
        static void actionTask(void *arg);

    public:
        void notifyMqttConnected()
        {
            m_mqtt_connected.store(true, std::memory_order_release);
        }

        void init(std::function<void(bool)> f)
        {
            m_crying_fn = f;
            s_cry_active = false;
            s_quiet_windows = 0;
            for (int i = 0; i < HISTORY_WINDOW_COUNT; ++i)
            {
                s_cry_hist[i] = 0.0f;
            }
            s_cry_hist_index = 0;
            s_cry_hist_count = 0;
        }

        void start(void)
        {
            xTaskCreateStaticPinnedToCore(actionTask, "action", ACTION_TASK_BUFF_SIZE, this, 5, m_action_task_buffer, &m_action_task_data, 1);
        }
    };

    void AppAudio::feedTask(void *arg)
    {
        AppAudio *obj{static_cast<AppAudio *>(arg)};
        int32_t i2s_buffer[I2S_READ_BUFFER_SAMPLES];

        while (true)
        {
            size_t bytes_read = 0;
            esp_err_t err = i2s_read(I2S_NUM_0, i2s_buffer,
                                     I2S_READ_BUFFER_SAMPLES * sizeof(int32_t),
                                     &bytes_read, portMAX_DELAY);
            if (err != ESP_OK)
            {
                continue;
            }

            const size_t samples_read = bytes_read / sizeof(int32_t);
            std::lock_guard<std::mutex> guard(obj->m_audio_buffer_mutex);
            for (size_t i = 0; i + 1 < samples_read; i += 2)
            {
                const int16_t left_sample = convertI2SSample(i2s_buffer[i]);
                const int16_t right_sample = convertI2SSample(i2s_buffer[i + 1]);
                const int32_t left_magnitude = left_sample < 0 ? -left_sample : left_sample;
                const int32_t right_magnitude = right_sample < 0 ? -right_sample : right_sample;
                const int16_t sample = left_magnitude >= right_magnitude ? left_sample : right_sample;
                obj->m_audio_buffer[obj->m_audio_buffer_ptr] = sample;
                obj->m_audio_buffer_ptr = (obj->m_audio_buffer_ptr + 1) % AUDIO_BUFFER_SIZE;
                if (obj->m_samples_captured < AUDIO_BUFFER_SIZE)
                {
                    ++obj->m_samples_captured;
                }
                ++obj->m_samples_since_last_inference;
            }
        }
    }

    void AppAudio::actionTask(void *arg)
    {
        AppAudio *obj{static_cast<AppAudio *>(arg)};

        while (!obj->m_mqtt_connected.load(std::memory_order_acquire))
        {
            vTaskDelay(pdMS_TO_TICKS(100));
        }

        vTaskDelay(pdMS_TO_TICKS(MQTT_SETTLE_DELAY_MS));

        while (!obj->allocateAudioBuffers())
        {
            vTaskDelay(pdMS_TO_TICKS(2000));
        }

        obj->initI2S();
        xTaskCreateStaticPinnedToCore(feedTask, "feed", FEED_TASK_BUFF_SIZE, obj, 5, m_feed_task_buffer, &m_feed_task_data, 0);
        ESP_LOGI("AppAudio", "Status: Monitoring | Cry: 0.0%% | Noise: 100.0%% | Baby crying: OFF");

        while (true)
        {
            bool inference_ready{false};

            {
                std::lock_guard<std::mutex> guard(obj->m_audio_buffer_mutex);
                if (obj->m_samples_captured == AUDIO_BUFFER_SIZE &&
                    obj->m_samples_since_last_inference >= AUDIO_WINDOW_ADVANCE_SAMPLES)
                {
                    const size_t window_start = static_cast<size_t>(obj->m_audio_buffer_ptr);
                    for (size_t i = 0; i < AUDIO_BUFFER_SIZE; ++i)
                    {
                        obj->m_inference_buffer[i] = obj->m_audio_buffer[(window_start + i) % AUDIO_BUFFER_SIZE];
                    }
                    obj->m_samples_since_last_inference = 0;
                    inference_ready = true;
                }
            }

            if (inference_ready)
            {
                const size_t largest_free_block = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
                if (largest_free_block < EI_CLASSIFIER_TFLITE_LARGEST_ARENA_SIZE)
                {
                    ESP_LOGW(TAG, "Skipping inference: largest contiguous free block is %u bytes (need %u)",
                             static_cast<unsigned int>(largest_free_block),
                             static_cast<unsigned int>(EI_CLASSIFIER_TFLITE_LARGEST_ARENA_SIZE));
                    vTaskDelay(pdMS_TO_TICKS(1000));
                    continue;
                }

                int peak_amplitude{0};
                double sum_squares{0.0};
                for (size_t i = 0; i < AUDIO_BUFFER_SIZE; ++i)
                {
                    const int32_t sample = obj->m_inference_buffer[i];
                    const int amplitude = sample < 0 ? -sample : sample;
                    if (amplitude > peak_amplitude)
                    {
                        peak_amplitude = amplitude;
                    }
                    sum_squares += static_cast<double>(sample) * sample;
                }
                const float rms = static_cast<float>(std::sqrt(sum_squares / AUDIO_BUFFER_SIZE));
                const float crest_factor = rms > 0.0f ? static_cast<float>(peak_amplitude) / rms : 0.0f;
                const bool crest_factor_passes = rms >= MIN_WINDOW_RMS && crest_factor >= MIN_CREST_FACTOR;

                float min_block_rms = 0.0f;
                float max_block_rms = 0.0f;
                for (int block = 0; block < RAIN_FILTER_BLOCK_COUNT; ++block)
                {
                    double block_sum_squares{0.0};
                    const size_t block_start = static_cast<size_t>(block * RAIN_FILTER_BLOCK_SIZE);
                    const size_t block_end = block_start + RAIN_FILTER_BLOCK_SIZE;
                    for (size_t i = block_start; i < block_end; ++i)
                    {
                        const double sample = obj->m_inference_buffer[i];
                        block_sum_squares += sample * sample;
                    }

                    const float block_rms = static_cast<float>(std::sqrt(block_sum_squares / RAIN_FILTER_BLOCK_SIZE));
                    if (block == 0 || block_rms < min_block_rms)
                    {
                        min_block_rms = block_rms;
                    }
                    if (block_rms > max_block_rms)
                    {
                        max_block_rms = block_rms;
                    }
                }
                const bool steady_ambient_noise = min_block_rms > 0.0f &&
                    (max_block_rms / min_block_rms) < MIN_ENVELOPE_MODULATION;
                const bool rain_filter_passes = crest_factor_passes && !steady_ambient_noise;

                auto get_data_fn = [&obj](size_t offset, size_t length, float *out_ptr) -> int
                {
                    for (size_t i = 0; i < length; ++i)
                    {
                        out_ptr[i] = static_cast<float>(obj->m_inference_buffer[offset + i]);
                    }
                    return 0;
                };

                signal_t features_signal{get_data_fn, AUDIO_BUFFER_SIZE};
                ei_impulse_result_t result = {nullptr};
                if (run_classifier(&features_signal, &result) == EI_IMPULSE_OK)
                {
                    const float crying_score = result.classification[CRYING_IDX].value;
                    const float noise_score = result.classification[NOISE_IDX].value;

                    // Rain rejected by either time-domain guard contributes no cry evidence.
                    const float effective_cry_score = rain_filter_passes ? crying_score : 0.0f;
                    const bool cry_vote = rain_filter_passes && crying_score >= CRYING_WINDOW_THRESHOLD;
                    s_cry_hist[s_cry_hist_index] = effective_cry_score;
                    s_cry_hist_index = (s_cry_hist_index + 1) % HISTORY_WINDOW_COUNT;
                    if (s_cry_hist_count < HISTORY_WINDOW_COUNT)
                    {
                        ++s_cry_hist_count;
                    }

                    int high_score_windows{0};
                    float recent_cry_score_sum{0.0f};
                    for (int i = 0; i < s_cry_hist_count; ++i)
                    {
                        recent_cry_score_sum += s_cry_hist[i];
                        if (s_cry_hist[i] >= CRYING_WINDOW_THRESHOLD)
                        {
                            ++high_score_windows;
                        }
                    }

                    const bool cry_detected = high_score_windows >= REQUIRED_CRY_WINDOWS &&
                        (s_cry_hist_count == HISTORY_WINDOW_COUNT &&
                         recent_cry_score_sum / HISTORY_WINDOW_COUNT >= CRYING_AVERAGE_THRESHOLD);
                    const float avg_cry = s_cry_hist_count == HISTORY_WINDOW_COUNT
                        ? recent_cry_score_sum / HISTORY_WINDOW_COUNT
                        : 0.0f;
                    bool crying_started{false};
                    bool crying_stopped{false};
                    if (cry_detected && !s_cry_active)
                    {
                        s_cry_active = true;
                        s_quiet_windows = 0;
                        crying_started = true;
                        obj->m_crying_fn(true);
                    }

                    if (!cry_vote)
                    {
                        if (s_cry_active)
                        {
                            ++s_quiet_windows;
                            if (s_quiet_windows >= REQUIRED_QUIET_WINDOWS)
                            {
                                s_cry_active = false;
                                s_quiet_windows = 0;
                                crying_stopped = true;
                                obj->m_crying_fn(false);
                            }
                        }
                    }
                    else
                    {
                        s_quiet_windows = 0;
                    }

                    float display_cry_pct;
                    if (rain_filter_passes && s_cry_active)
                    {
                        display_cry_pct = avg_cry >= 0.95f ? 100.0f : avg_cry * 100.0f;
                    }
                    else
                    {
                        display_cry_pct = rain_filter_passes ? (1.0f - noise_score) * 100.0f : 0.0f;
                    }
                    const float display_noise_pct = 100.0f - display_cry_pct;

                    if (crying_started)
                    {
                        ESP_LOGI("AppAudio", "Status: CRYING DETECTED | Cry: %.1f%% | Noise: %.1f%% | Baby crying: ON", display_cry_pct, display_noise_pct);
                    }
                    else if (crying_stopped)
                    {
                        ESP_LOGI("AppAudio", "Status: Noise / Quiet | Cry: %.1f%% | Noise: %.1f%% | Baby crying: OFF", display_cry_pct, display_noise_pct);
                    }
                }
                else
                {
                    ESP_LOGW(TAG, "Audio classifier failed");
                }
            }

            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
}
