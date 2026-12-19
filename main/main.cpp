
#include "AppAudio.hpp"
#include "AppDriver.hpp"
#include "AppRmaker.hpp"
#include "AppMem.hpp"
#include <app_wifi.h>
#include <esp_err.h>

namespace
{
    app::AppAudio app_audio;
    app::AppDriver app_driver;
    app::AppRmaker app_rmaker;
    app::AppMem app_mem;
}

extern "C" void app_main()
{
    app_mem.print();
    app_driver.init();
    app_audio.init([](bool crying)
                    { app_rmaker.update(crying); });
    app_rmaker.init([]()
                    { app_audio.notifyMqttConnected(); });

    app_mem.print();
    app_rmaker.start();
    ESP_ERROR_CHECK(app_wifi_start(POP_TYPE_RANDOM));
    app_audio.start();

    app_mem.monitor();
}
