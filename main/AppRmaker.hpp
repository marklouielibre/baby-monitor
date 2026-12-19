// https://rainmaker.espressif.com/docs/standard-types.html

#pragma once

#include <cstring>
#include <cstdint>
#include <functional>
#include <utility>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include <esp_rmaker_core.h>
#include <esp_rmaker_standard_types.h>
#include <esp_rmaker_standard_params.h>
#include <esp_rmaker_standard_devices.h>
#include <esp_rmaker_common_events.h>
#include <esp_rmaker_utils.h>
#include <esp_rmaker_mqtt.h>
#include <esp_event.h>
#include <esp_err.h>
#include <esp_log.h>

namespace app
{
    class AppRmaker
    {
    private:
        esp_rmaker_node_t *m_rmaker_node;
        esp_rmaker_device_t *m_device;
        esp_rmaker_param_t *m_cry_param;
        std::function<void()> m_mqtt_connected_fn;
        static constexpr const char *TAG = "AppRmaker";

        static void eventHandler(void *arg, esp_event_base_t, int32_t, void *)
        {
            auto *obj = static_cast<AppRmaker *>(arg);
            ESP_LOGI(TAG, "RainMaker MQTT connected");
            if (obj->m_mqtt_connected_fn)
            {
                obj->m_mqtt_connected_fn();
            }
        }

    public:
        AppRmaker() : m_rmaker_node(nullptr), m_device(nullptr), m_cry_param(nullptr) {}

        void init(std::function<void()> mqtt_connected_fn)
        {
            m_mqtt_connected_fn = std::move(mqtt_connected_fn);
            esp_rmaker_time_set_timezone(CONFIG_ESP_RMAKER_DEF_TIMEZONE);
            esp_rmaker_config_t rainmaker_cfg = {
                .enable_time_sync = true,
            };
            m_rmaker_node = esp_rmaker_node_init(&rainmaker_cfg, "Baby node", "esp.node.sensor");
            if (m_rmaker_node == nullptr)
            {
                ESP_LOGE(TAG, "Failed to initialize the RainMaker node");
                ESP_ERROR_CHECK(ESP_FAIL);
            }

            // Use a standard generic device type so the RainMaker app can render a device card.
            // "esp.device.sensor" is not one of the standard types supported by this SDK/app.
            m_device = esp_rmaker_device_create("Cry sensor", ESP_RMAKER_DEVICE_OTHER, (void *)this);
            if (m_device == nullptr)
            {
                ESP_LOGE(TAG, "Failed to create the RainMaker device");
                ESP_ERROR_CHECK(ESP_FAIL);
            }
            auto *name_param = esp_rmaker_name_param_create(ESP_RMAKER_DEF_NAME_PARAM, "Cry sensor");
            if (name_param == nullptr)
            {
                ESP_LOGE(TAG, "Failed to create the RainMaker name parameter");
                ESP_ERROR_CHECK(ESP_FAIL);
            }
            ESP_ERROR_CHECK(esp_rmaker_device_add_param(m_device, name_param));

            m_cry_param = esp_rmaker_param_create("Baby crying", ESP_RMAKER_PARAM_TOGGLE, esp_rmaker_bool(false), PROP_FLAG_READ);
            if (m_cry_param == nullptr)
            {
                ESP_LOGE(TAG, "Failed to create the crying parameter");
                ESP_ERROR_CHECK(ESP_FAIL);
            }
            ESP_ERROR_CHECK(esp_rmaker_param_add_ui_type(m_cry_param, ESP_RMAKER_UI_TOGGLE));
            ESP_ERROR_CHECK(esp_rmaker_device_add_param(m_device, m_cry_param));
            ESP_ERROR_CHECK(esp_rmaker_device_assign_primary_param(m_device, m_cry_param));

            ESP_ERROR_CHECK(esp_rmaker_node_add_device(m_rmaker_node, m_device));

            ESP_ERROR_CHECK(esp_event_handler_register(RMAKER_COMMON_EVENT, RMAKER_MQTT_EVENT_CONNECTED, &eventHandler, this));
        }

        void start()
        {
            ESP_ERROR_CHECK(esp_rmaker_start());
        }

        void update(bool state)
        {
            esp_err_t err = esp_rmaker_param_update_and_report(m_cry_param, esp_rmaker_bool(state));
            if (err != ESP_OK)
            {
                ESP_LOGW(TAG, "Failed to report crying state: %s", esp_err_to_name(err));
            }
            if (state)
            {
                esp_rmaker_raise_alert("crying");
            }
        }
    };

}
