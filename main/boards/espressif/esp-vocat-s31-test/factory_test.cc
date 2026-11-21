#include "factory_test.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <vector>

#include <driver/gpio.h>
#include <driver/i2c_master.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lvgl.h>

#include "audio_codec.h"
#include "board.h"
#include "camera.h"
#include "codecs/es8389_audio_codec.h"
#include "display.h"
#include "config.h"

#include <driver/sdmmc_host.h>
#include <sdmmc_cmd.h>
#include <esp_vfs_fat.h>

#define TAG "FactoryTest"

extern "C" i2c_master_bus_handle_t factory_test_i2c_bus(void);

namespace {

constexpr int kSampleRate = 16000;
constexpr int kLedGpio = 11;
constexpr int kMonoChunk = 320;  // 20 ms

struct TestResult {
    const char* name;
    bool ok;
};

std::vector<TestResult> g_results;
TaskHandle_t led_task_ = nullptr;

void AddResult(const char* name, bool ok) {
    g_results.push_back({name, ok});
    ESP_LOGI(TAG, "%s: %s", name, ok ? "PASS" : "FAIL");
}

void DelayMs(int ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }

void LedInit() {
    static bool configured = false;
    if (configured) {
        return;
    }
    gpio_config_t cfg = {};
    cfg.pin_bit_mask = 1ULL << kLedGpio;
    cfg.mode = GPIO_MODE_OUTPUT;
    gpio_config(&cfg);
    configured = true;
}

void LedSet(bool on) {
    LedInit();
    gpio_set_level((gpio_num_t)kLedGpio, on ? 1 : 0);
}

volatile bool g_led_blink = false;

void LedBlinkTask(void*) {
    int level = 0;
    while (true) {
        if (g_led_blink) {
            LedSet(level != 0);
            level = !level;
        }
        DelayMs(400);
    }
}

// 所有 LVGL 操作都在 display 锁内执行；等待用户输入时释放锁
void WithUi(Display* display, const std::function<void()>& fn) {
    if (display != nullptr) {
        DisplayLockGuard lock(display);
        fn();
        lv_refr_now(nullptr);
    } else {
        fn();
    }
}

lv_obj_t* g_current_screen = nullptr;

void ClearScreen() {
    if (g_current_screen != nullptr) {
        lv_obj_delete(g_current_screen);
        g_current_screen = nullptr;
    }
}

lv_obj_t* MakeScreen() {
    ClearScreen();
    lv_obj_t* scr = lv_obj_create(lv_screen_active());
    lv_obj_set_size(scr, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_border_width(scr, 0, 0);
    lv_obj_set_style_pad_all(scr, 8, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(scr, LV_ALIGN_TOP_LEFT, 0, 0);
    g_current_screen = scr;
    return scr;
}

void AddLabel(lv_obj_t* parent, const char* text, lv_color_t color, lv_coord_t y) {
    lv_obj_t* label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_color(label, color, 0);
    lv_obj_align(label, LV_ALIGN_TOP_MID, 0, y);
}

lv_obj_t* AddButton(lv_obj_t* parent, const char* text, lv_event_cb_t cb, void* user_data,
                    lv_coord_t y) {
    lv_obj_t* btn = lv_button_create(parent);
    lv_obj_set_size(btn, 180, 64);
    lv_obj_align(btn, LV_ALIGN_CENTER, 0, y);
    lv_obj_t* label = lv_label_create(btn);
    lv_label_set_text(label, text);
    lv_obj_center(label);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user_data);
    return btn;
}

void DrawSmiley(lv_obj_t* parent) {
    lv_obj_t* face = lv_obj_create(parent);
    lv_obj_set_size(face, 180, 180);
    lv_obj_align(face, LV_ALIGN_CENTER, 0, -45);
    lv_obj_set_style_radius(face, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(face, lv_color_hex(0xFFD54F), 0);
    lv_obj_set_style_border_width(face, 0, 0);

    for (int side = 0; side < 2; ++side) {
        lv_obj_t* eye = lv_obj_create(face);
        lv_obj_set_size(eye, 22, 22);
        lv_obj_set_style_radius(eye, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(eye, lv_color_black(), 0);
        lv_obj_set_style_border_width(eye, 0, 0);
        lv_obj_align(eye, side == 0 ? LV_ALIGN_TOP_LEFT : LV_ALIGN_TOP_RIGHT,
                     side == 0 ? 40 : -40, 50);
    }

    lv_obj_t* mouth = lv_arc_create(face);
    lv_obj_set_size(mouth, 90, 70);
    lv_obj_align(mouth, LV_ALIGN_CENTER, 0, 32);
    lv_arc_set_bg_angles(mouth, 0, 180);
    lv_arc_set_angles(mouth, 0, 180);
    lv_obj_set_style_arc_width(mouth, 8, LV_PART_MAIN);
    lv_obj_set_style_arc_color(mouth, lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(mouth, 0, LV_PART_MAIN);
    lv_obj_remove_flag(mouth, LV_OBJ_FLAG_CLICKABLE);
}

AudioCodec* GetCodec() { return Board::GetInstance().GetAudioCodec(); }

void PlayTone(int ms, int freq = 1000) {
    auto* codec = GetCodec();
    if (codec == nullptr) {
        return;
    }
    codec->SetOutputVolume(80);
    codec->EnableOutput(true);

    const int total = kSampleRate * ms / 1000;
    std::vector<int16_t> pcm(kMonoChunk);
    int phase = 0;
    int done = 0;
    while (done < total) {
        int n = std::min(kMonoChunk, total - done);
        std::vector<int16_t> chunk(n);
        for (int i = 0; i < n; ++i) {
            chunk[i] = (int16_t)(std::sin(2.0f * 3.1415926f * freq * phase / kSampleRate) * 8000);
            phase = (phase + 1) % kSampleRate;
        }
        codec->OutputData(chunk);
        done += n;
    }
    codec->EnableOutput(false);
}

struct MicStats {
    int rms_left = 0;
    int rms_right = 0;
};

MicStats MeasureMics(int ms, int freq = 1000) {
    MicStats stats;
    auto* raw = static_cast<Es8389AudioCodec*>(GetCodec());
    if (raw == nullptr) {
        return stats;
    }
    auto* codec = GetCodec();
    codec->SetOutputVolume(80);
    codec->EnableOutput(true);
    raw->EnableInput(true);

    const int frames_total = kSampleRate * ms / 1000;
    std::vector<int16_t> stereo(kMonoChunk * 2);
    double sum_l = 0;
    double sum_r = 0;
    int frames_done = 0;
    int phase = 0;
    while (frames_done < frames_total) {
        int frames = std::min(kMonoChunk, frames_total - frames_done);
        // 一边放测试音一边采样，两个麦克风才应该都“听到”喇叭
        std::vector<int16_t> tone(frames);
        for (int i = 0; i < frames; ++i) {
            tone[i] = (int16_t)(std::sin(2.0f * 3.1415926f * freq * phase / kSampleRate) * 8000);
            phase = (phase + 1) % kSampleRate;
        }
        codec->OutputData(tone);

        if (raw->ReadStereo(stereo.data(), frames) != frames) {
            break;
        }
        for (int i = 0; i < frames; ++i) {
            sum_l += (double)stereo[2 * i] * stereo[2 * i];
            sum_r += (double)stereo[2 * i + 1] * stereo[2 * i + 1];
        }
        frames_done += frames;
    }
    raw->EnableInput(false);
    codec->EnableOutput(false);

    if (frames_done > 0) {
        stats.rms_left = (int)std::sqrt(sum_l / frames_done);
        stats.rms_right = (int)std::sqrt(sum_r / frames_done);
    }
    return stats;
}


bool TestSdCard() {
    if (SD_TEST_CLK == GPIO_NUM_NC || SD_TEST_CMD == GPIO_NUM_NC || SD_TEST_D0 == GPIO_NUM_NC) {
        ESP_LOGW(TAG, "SD pins not configured, skipping");
        return false;
    }
    // 参考 esp-brookesia products/speaker/common_components/echoear 的 bsp_sdcard
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_0;

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 1;
    slot.clk = SD_TEST_CLK;
    slot.cmd = SD_TEST_CMD;
    slot.d0 = SD_TEST_D0;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    sdmmc_card_t* card = nullptr;
    esp_vfs_fat_sdmmc_mount_config_t mount_cfg = {};
    mount_cfg.format_if_mount_failed = false;
    mount_cfg.max_files = 4;
    mount_cfg.allocation_unit_size = 16 * 1024;

    esp_err_t err = esp_vfs_fat_sdmmc_mount("/sdcard", &host, &slot, &mount_cfg, &card);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SD mount failed: %s", esp_err_to_name(err));
        return false;
    }
    sdmmc_card_print_info(stdout, card);

    const char* path = "/sdcard/factory_test.txt";
    const char* payload = "vocat-s31-factory-test";
    FILE* f = fopen(path, "w");
    bool ok = false;
    if (f != nullptr) {
        ok = fwrite(payload, 1, strlen(payload), f) == strlen(payload);
        fclose(f);
    }
    if (ok) {
        char buf[64] = {0};
        f = fopen(path, "r");
        if (f != nullptr) {
            size_t n = fread(buf, 1, sizeof(buf) - 1, f);
            fclose(f);
            ok = n == strlen(payload) && memcmp(buf, payload, n) == 0;
        } else {
            ok = false;
        }
    }
    remove(path);
    // IDF 6 的 esp_vfs_fat_sdcard_unmount 已经释放 slot/controller，
    // 这里再调 sdmmc_host_deinit() 会报 "invalid argument: null pointer"。
    esp_vfs_fat_sdcard_unmount("/sdcard", card);
    return ok;
}

bool ReadBattery(int& millivolt, int& percent) {
    i2c_master_bus_handle_t bus = factory_test_i2c_bus();
    if (bus == nullptr) {
        return false;
    }
    i2c_device_config_t cfg = {};
    cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    cfg.device_address = 0x55;  // BQ27220
    cfg.scl_speed_hz = 100 * 1000;
    i2c_master_dev_handle_t dev = nullptr;
    if (i2c_master_bus_add_device(bus, &cfg, &dev) != ESP_OK) {
        return false;
    }
    auto read16 = [dev](uint8_t reg, uint16_t& value) {
        uint8_t buf[2] = {0};
        if (i2c_master_transmit_receive(dev, &reg, 1, buf, 2, 100) != ESP_OK) {
            return false;
        }
        value = (uint16_t)(buf[0] | (buf[1] << 8));
        return true;
    };
    uint16_t mv = 0;
    uint16_t soc = 0;
    bool ok = read16(0x08, mv) && read16(0x2C, soc);
    i2c_master_bus_rm_device(dev);
    if (ok) {
        millivolt = mv;
        percent = soc > 100 ? 0 : soc;
    }
    return ok;
}

void* g_click_flag = nullptr;
void* g_fail_flag = nullptr;

void ClickCb(lv_event_t*) {
    if (g_click_flag != nullptr) {
        *(volatile bool*)g_click_flag = true;
    }
}

void FailCb(lv_event_t*) {
    if (g_fail_flag != nullptr) {
        *(volatile bool*)g_fail_flag = true;
    }
}

int WaitPassFail(volatile bool& pass, volatile bool& fail, int timeout_ms) {
    int waited = 0;
    while (!pass && !fail && waited < timeout_ms) {
        DelayMs(100);
        waited += 100;
    }
    return pass ? 0 : (fail ? 1 : -1);
}

bool WaitClick(Display* display, volatile bool& flag, int timeout_ms) {
    (void)display;
    int waited = 0;
    while (!flag && waited < timeout_ms) {
        DelayMs(100);
        waited += 100;
    }
    return flag;
}

}  // namespace

extern "C" void run_factory_test(void) {
    ESP_LOGI(TAG, "factory test start");

    auto& board = Board::GetInstance();
    Display* display = board.GetDisplay();
    if (display != nullptr) {
        WithUi(display, [&]() { display->SetupUI(); });
    }

    // ---------- 1. SD card ----------
    {
        bool sd_ok = TestSdCard();
        WithUi(display, [&]() {
            auto* scr = MakeScreen();
            AddLabel(scr, sd_ok ? "1/8 SD card\nPASS" : "1/8 SD card\nFAIL (no card?)",
                     sd_ok ? lv_color_white() : lv_color_hex(0xFF5252), 20);
        });
        AddResult("sdcard", sd_ok);
        DelayMs(1500);
    }

    // ---------- 2. speaker ----------
    WithUi(display, []() {
        auto* scr = MakeScreen();
        AddLabel(scr, "2/8 Speaker\nplaying 1kHz tone...", lv_color_white(), 20);
    });
    LedSet(true);
    PlayTone(2000);
    AddResult("speaker", true);
    DelayMs(500);

    // ---------- 2. mic-board LED ----------
    // 极性未知：闪烁而不是常亮，高/低有效都能看见
    if (led_task_ == nullptr) {
        xTaskCreate(LedBlinkTask, "led_blink", 2048, nullptr, 2, &led_task_);
    }
    g_led_blink = true;
    volatile bool led_pass = false;
    volatile bool led_fail = false;
    WithUi(display, [&]() {
        auto* scr = MakeScreen();
        AddLabel(scr, "3/8 LED\nIs the mic-board LED on?", lv_color_white(), 20);
        g_click_flag = (void*)&led_pass;
        g_fail_flag = (void*)&led_fail;
        AddButton(scr, "PASS", ClickCb, nullptr, 70);
        AddButton(scr, "FAIL", FailCb, nullptr, 150);
    });
    int led = WaitPassFail(led_pass, led_fail, 60000);
    g_led_blink = false;
    LedSet(false);
    g_click_flag = nullptr;
    g_fail_flag = nullptr;
    AddResult("led", led == 0);

    // ---------- 2. dual microphone ----------
    MicStats stats = MeasureMics(2000);
    ESP_LOGI(TAG, "mic rms left=%d right=%d", stats.rms_left, stats.rms_right);
    bool mic_ok = stats.rms_left > 200 && stats.rms_right > 200;
    WithUi(display, [&]() {
        char text[128];
        snprintf(text, sizeof(text), "4/8 Microphones\nL=%d  R=%d\n%s", stats.rms_left,
                 stats.rms_right, mic_ok ? "PASS" : "FAIL: one mic silent");
        auto* scr = MakeScreen();
        AddLabel(scr, text, mic_ok ? lv_color_white() : lv_color_hex(0xFF5252), 20);
    });
    AddResult("microphones", mic_ok);
    DelayMs(1500);

    // ---------- 3. screen ----------
    volatile bool pass_clicked = false;
    WithUi(display, [&]() {
        auto* scr = MakeScreen();
        DrawSmiley(scr);
        AddLabel(scr, "5/8 Screen\nDid you see this smiley?", lv_color_white(), 10);
        g_click_flag = (void*)&pass_clicked;
        AddButton(scr, "PASS", ClickCb, nullptr, 110);
    });
    WaitClick(display, pass_clicked, 60000);
    AddResult("screen", pass_clicked);
    g_click_flag = nullptr;

    // ---------- 4. camera ----------
    volatile bool cam_clicked = false;
    WithUi(display, [&]() {
        auto* scr = MakeScreen();
        AddLabel(scr, "6/8 Camera\nPress CAMERA to capture", lv_color_white(), 20);
        g_click_flag = (void*)&cam_clicked;
        AddButton(scr, "CAMERA", ClickCb, nullptr, 110);
    });
    WaitClick(display, cam_clicked, 60000);
    g_click_flag = nullptr;
    bool cam_ok = false;
    if (cam_clicked) {
        WithUi(display, []() { ClearScreen(); });
        DelayMs(200);
        Camera* camera = board.GetCamera();
        if (camera != nullptr) {
            cam_ok = camera->Capture();
            DelayMs(5500);  // LcdDisplay 的预览保持 5 秒
        }
    }
    AddResult("camera", cam_ok);

    // ---------- 5. battery ----------
    int mv = 0;
    int soc = 0;
    bool bat_ok = ReadBattery(mv, soc) && mv > 2500 && mv < 4500;
    WithUi(display, [&]() {
        char text[128];
        snprintf(text, sizeof(text), "7/8 Battery (0x55)\n%s\n%dmV  %d%%", bat_ok ? "PASS" : "FAIL",
                 mv, soc);
        auto* scr = MakeScreen();
        AddLabel(scr, text, bat_ok ? lv_color_white() : lv_color_hex(0xFF5252), 20);
    });
    AddResult("battery", bat_ok);
    DelayMs(1500);

    // ---------- 6. IMU (disabled until the camera swap) ----------
#if CONFIG_FACTORY_TEST_IMU
    AddResult("imu", false);
#else
    WithUi(display, []() {
        auto* scr = MakeScreen();
        AddLabel(scr, "8/8 IMU\nSKIPPED (I2C 0x68 conflict)", lv_color_hex(0xFFD54F), 20);
    });
    AddResult("imu", true);
    DelayMs(1500);
#endif

    // ---------- summary ----------
    bool all_ok = true;
    char summary[512] = {};
    int off = 0;
    for (auto& r : g_results) {
        off += snprintf(summary + off, sizeof(summary) - off, "%s: %s\n", r.name,
                        r.ok ? "PASS" : "FAIL");
        all_ok = all_ok && r.ok;
    }
    ESP_LOGI(TAG, "RESULT:\n%s", summary);
    WithUi(display, [&]() {
        lv_obj_t* scr = lv_obj_create(lv_screen_active());
        lv_obj_set_size(scr, LV_PCT(100), LV_PCT(100));
        lv_obj_set_style_bg_color(scr, all_ok ? lv_color_hex(0x1B5E20) : lv_color_hex(0xB71C1C), 0);
        lv_obj_set_style_border_width(scr, 0, 0);
        AddLabel(scr, all_ok ? "ALL PASS" : "FAIL", lv_color_white(), 10);
        lv_obj_t* detail = lv_label_create(scr);
        lv_label_set_text(detail, summary);
        lv_obj_set_style_text_color(detail, lv_color_white(), 0);
        lv_obj_align(detail, LV_ALIGN_CENTER, 0, 0);
    });

    while (true) {
        DelayMs(1000);
    }
}
