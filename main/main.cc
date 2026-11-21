#include <esp_log.h>
#include <esp_err.h>
#include <nvs.h>
#include <nvs_flash.h>
#include <driver/gpio.h>
#include <esp_event.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "application.h"

#if CONFIG_FACTORY_TEST
extern "C" void run_factory_test(void);
#endif

#if CONFIG_BT_ENABLED
#include "bt/bluetooth_audio.h"
static void bluetooth_audio_start() { BluetoothAudio::GetInstance().Start(); }
#endif

#define TAG "main"

extern "C" void app_main(void)
{
    // Initialize NVS flash for WiFi configuration
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "Erasing NVS flash to fix corruption");
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

#if CONFIG_FACTORY_TEST
    // 工厂测试固件：不启动小智主流程
    run_factory_test();
    return;
#endif

    // Initialize and run the application
    auto& app = Application::GetInstance();
    app.Initialize();

#if CONFIG_BT_ENABLED
    // 经典蓝牙 A2DP Sink（手机连上后当蓝牙音箱播放音乐）
    bluetooth_audio_start();
#endif
    app.Run();  // This function runs the main event loop and never returns
}
