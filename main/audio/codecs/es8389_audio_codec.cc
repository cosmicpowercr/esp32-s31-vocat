#include "es8389_audio_codec.h"

#include <esp_log.h>
#include <esp_timer.h>
#include <cstdlib>
#include <cstdio>
#include <cstring>

static const char TAG[] = "Es8389AudioCodec";

Es8389AudioCodec::Es8389AudioCodec(void* i2c_master_handle, i2c_port_t i2c_port, int input_sample_rate, int output_sample_rate,
    gpio_num_t mclk, gpio_num_t bclk, gpio_num_t ws, gpio_num_t dout, gpio_num_t din,
    gpio_num_t pa_pin, uint8_t es8389_addr, bool use_mclk, int input_channels, int output_channels,
    int slot_bits) {
    slot_bits_ = slot_bits;
    duplex_ = true; // 是否双工
    input_reference_ = false; // 是否使用参考输入，实现回声消除
    input_channels_ = input_channels; // 输入通道数
    output_channels_ = output_channels; // 输出通道数
    input_sample_rate_ = input_sample_rate;
    output_sample_rate_ = output_sample_rate;
    input_gain_ = 40;
    pa_pin_ = pa_pin;
    CreateDuplexChannels(mclk, bclk, ws, dout, din);

    // Do initialize of related interface: data_if, ctrl_if and gpio_if
    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = I2S_NUM_0,
        .rx_handle = rx_handle_,
        .tx_handle = tx_handle_,
    };
    data_if_ = audio_codec_new_i2s_data(&i2s_cfg);
    assert(data_if_ != NULL);

    // Output
    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = i2c_port,
        .addr = es8389_addr,
        .bus_handle = i2c_master_handle,
    };
    ctrl_if_ = audio_codec_new_i2c_ctrl(&i2c_cfg);
    assert(ctrl_if_ != NULL);

    gpio_if_ = audio_codec_new_gpio();
    assert(gpio_if_ != NULL);

    es8389_codec_cfg_t es8389_cfg = {};
    es8389_cfg.ctrl_if = ctrl_if_;
    es8389_cfg.gpio_if = gpio_if_;
    es8389_cfg.codec_mode = ESP_CODEC_DEV_WORK_MODE_BOTH;
    es8389_cfg.pa_pin = pa_pin;
    es8389_cfg.use_mclk = use_mclk;
    es8389_cfg.hw_gain.pa_voltage = 5.0;
    es8389_cfg.hw_gain.codec_dac_voltage = 3.3;
    es8389_cfg.codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC;
    codec_if_ = es8389_codec_new(&es8389_cfg);
    assert(codec_if_ != NULL);

    // DAC 和 ADC 各自一个 codec 实例：官方固件（esp_board_manager / brookesia）
    // 就是 audio_dac、audio_adc 两个独立 esp_codec_dev，各自跑一遍 es8389_open。
    // 共用一个实例时，输入打开只会走 set_fs，不会再做 ADC 相关的初始化。
    es8389_cfg.codec_mode = ESP_CODEC_DEV_WORK_MODE_ADC;
    codec_if_in_ = es8389_codec_new(&es8389_cfg);
    assert(codec_if_in_ != NULL);

    esp_codec_dev_cfg_t outdev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = codec_if_,
        .data_if = data_if_,
    };
    output_dev_ = esp_codec_dev_new(&outdev_cfg);
    assert(output_dev_ != NULL);

    esp_codec_dev_cfg_t indev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_IN,
        .codec_if = codec_if_in_,
        .data_if = data_if_,
    };
    input_dev_ = esp_codec_dev_new(&indev_cfg);
    assert(input_dev_ != NULL);
    esp_codec_set_disable_when_closed(output_dev_, false);
    esp_codec_set_disable_when_closed(input_dev_, false);
    ESP_LOGI(TAG, "Es8389AudioCodec initialized");
}

Es8389AudioCodec::~Es8389AudioCodec() {
    ESP_ERROR_CHECK(esp_codec_dev_close(output_dev_));
    esp_codec_dev_delete(output_dev_);
    ESP_ERROR_CHECK(esp_codec_dev_close(input_dev_));
    esp_codec_dev_delete(input_dev_);

    audio_codec_delete_codec_if(codec_if_in_);
    audio_codec_delete_codec_if(codec_if_);
    audio_codec_delete_ctrl_if(ctrl_if_);
    audio_codec_delete_gpio_if(gpio_if_);
    audio_codec_delete_data_if(data_if_);
}

void Es8389AudioCodec::CreateDuplexChannels(gpio_num_t mclk, gpio_num_t bclk, gpio_num_t ws, gpio_num_t dout, gpio_num_t din) {
    assert(input_sample_rate_ == output_sample_rate_);

    i2s_chan_config_t chan_cfg = {
        .id = I2S_NUM_0,
        .role = I2S_ROLE_MASTER,
        .dma_desc_num = 6,
        .dma_frame_num = 240,
        .auto_clear_after_cb = true,
        .auto_clear_before_cb = false,
        .intr_priority = 0,
    };
    ESP_ERROR_CHECK(i2s_new_channel(&chan_cfg, &tx_handle_, &rx_handle_));

    i2s_std_config_t std_cfg = {
        .clk_cfg = {
            .sample_rate_hz = (uint32_t)output_sample_rate_,
            .clk_src = I2S_CLK_SRC_DEFAULT,
#if SOC_I2S_HW_VERSION_2
            .ext_clk_freq_hz = 0,
#endif
            .mclk_multiple = I2S_MCLK_MULTIPLE_256,
        },
        .slot_cfg = {
            .data_bit_width = (slot_bits_ == 32) ? I2S_DATA_BIT_WIDTH_32BIT : I2S_DATA_BIT_WIDTH_16BIT,
            .slot_bit_width = (slot_bits_ == 32) ? I2S_SLOT_BIT_WIDTH_32BIT : I2S_SLOT_BIT_WIDTH_AUTO,
            .slot_mode = I2S_SLOT_MODE_STEREO,
            .slot_mask = I2S_STD_SLOT_BOTH,
            .ws_width = (slot_bits_ == 32) ? I2S_DATA_BIT_WIDTH_32BIT : I2S_DATA_BIT_WIDTH_16BIT,
            .ws_pol = false,
            .bit_shift = true,
            .left_align = true,
            .big_endian = false,
            .bit_order_lsb = false
        },
        .gpio_cfg = {
            .mclk = mclk,
            .bclk = bclk,
            .ws = ws,
            .dout = dout,
            .din = din,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false
            }
        }
    };

    ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx_handle_, &std_cfg));
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(rx_handle_, &std_cfg));
    ESP_ERROR_CHECK(i2s_channel_enable(tx_handle_));
    ESP_ERROR_CHECK(i2s_channel_enable(rx_handle_));
    ESP_LOGI(TAG, "Duplex channels created");
}

void Es8389AudioCodec::SetOutputVolume(int volume) {
    ESP_ERROR_CHECK(esp_codec_dev_set_out_vol(output_dev_, volume));
    AudioCodec::SetOutputVolume(volume);
}

void Es8389AudioCodec::EnableInput(bool enable) {
    std::lock_guard<std::mutex> lock(data_if_mutex_);
    if (enable == input_enabled_) {
        return;
    }
    if (enable) {
        esp_codec_dev_sample_info_t fs = {
            .bits_per_sample = (uint8_t)slot_bits_,
            .channel = 2,
            .channel_mask = 0,
            .sample_rate = (uint32_t)input_sample_rate_,
            .mclk_multiple = 0,
        };
        ESP_ERROR_CHECK(esp_codec_dev_open(input_dev_, &fs));
        ESP_ERROR_CHECK(esp_codec_dev_set_in_gain(input_dev_, input_gain_));
    } else {
        ESP_ERROR_CHECK(esp_codec_dev_close(input_dev_));
    }
    AudioCodec::EnableInput(enable);
}

void Es8389AudioCodec::EnableOutput(bool enable) {
    std::lock_guard<std::mutex> lock(data_if_mutex_);
    if (enable == output_enabled_) {
        return;
    }
    if (enable) {
        if (!output_device_opened_) {
            // 播放 16bit，声道数跟随 output_channels_
            esp_codec_dev_sample_info_t fs = {
                .bits_per_sample = (uint8_t)slot_bits_,
                .channel = (uint8_t)output_channels_,
                .channel_mask = 0,
                .sample_rate = (uint32_t)output_sample_rate_,
                .mclk_multiple = 0,
            };
            ESP_ERROR_CHECK(esp_codec_dev_open(output_dev_, &fs));
            output_device_opened_ = true;
        }
        ESP_ERROR_CHECK(esp_codec_dev_set_out_vol(output_dev_, output_volume_));
        ESP_ERROR_CHECK(esp_codec_dev_set_out_mute(output_dev_, false));
        if (pa_pin_ != GPIO_NUM_NC) {
            gpio_set_level(pa_pin_, 1);
        }
    } else {
        // Keep the ES8389 TX data interface open. On ESP32-S3 the RX channel
        // uses the paired TX channel as its clock source, and reopening TX via
        // esp_codec_dev after it has been closed can leave the IDF 6 duplex
        // channel silent even though esp_codec_dev_open reports success.
        // Muting preserves the logical power state without reconfiguring I2S.
        if (output_device_opened_) {
            ESP_ERROR_CHECK(esp_codec_dev_set_out_mute(output_dev_, true));
        }
        if (pa_pin_ != GPIO_NUM_NC) {
            gpio_set_level(pa_pin_, 0);
        }
    }
    AudioCodec::EnableOutput(enable);
}

int Es8389AudioCodec::Read(int16_t* dest, int samples) {
    if (!input_enabled_) {
        return samples;
    }
    // ES8389 的 I2S 必须按 2 声道帧收发；上层（AFE）仍然按单声道使用，这里下混
    constexpr int ch = 2;

    if (slot_bits_ == 32) {
        static std::vector<int32_t> raw;
        raw.resize(static_cast<size_t>(samples) * ch);
        ESP_ERROR_CHECK_WITHOUT_ABORT(
            esp_codec_dev_read(input_dev_, raw.data(), raw.size() * sizeof(int32_t)));
        if (ch == 2) {
            for (int i = 0; i < samples; ++i) {
                int32_t l = raw[2 * i] >> 16;
                int32_t r = raw[2 * i + 1] >> 16;
                dest[i] = (int16_t)((l + r) / 2);
            }
        } else {
            for (int i = 0; i < samples; ++i) {
                dest[i] = (int16_t)(raw[i] >> 16);
            }
        }
    } else {
        static std::vector<int16_t> raw16;
        raw16.resize(static_cast<size_t>(samples) * ch);
        ESP_ERROR_CHECK_WITHOUT_ABORT(
            esp_codec_dev_read(input_dev_, raw16.data(), raw16.size() * sizeof(int16_t)));
        if (ch == 2) {
            for (int i = 0; i < samples; ++i) {
                dest[i] = (int16_t)(((int)raw16[2 * i] + raw16[2 * i + 1]) / 2);
            }
        } else {
            memcpy(dest, raw16.data(), samples * sizeof(int16_t));
        }
    }

    return samples;
}

int Es8389AudioCodec::ReadStereo(int16_t* dest, int frames) {
    if (!input_enabled_ || slot_bits_ != 32) {
        return 0;
    }
    static std::vector<int32_t> raw;
    raw.resize(static_cast<size_t>(frames) * 2);
    if (esp_codec_dev_read(input_dev_, raw.data(), raw.size() * sizeof(int32_t)) !=
        ESP_CODEC_DEV_OK) {
        return 0;
    }
    for (int i = 0; i < frames; ++i) {
        dest[2 * i] = (int16_t)(raw[2 * i] >> 16);
        dest[2 * i + 1] = (int16_t)(raw[2 * i + 1] >> 16);
    }
    return frames;
}

int Es8389AudioCodec::Write(const int16_t* data, int samples) {
    if (output_enabled_) {
        if (slot_bits_ == 32) {
            // ES8389 在无 MCLK 时要求 32bit 槽宽：16bit PCM 左移 16 位放进 32bit slot
            std::vector<int32_t> out(static_cast<size_t>(samples) * (output_channels_ > 1 ? output_channels_ : 1));
            for (int i = 0; i < samples; ++i) {
                int32_t v = static_cast<int32_t>(data[i]) << 16;
                if (output_channels_ > 1) {
                    for (int ch = 0; ch < output_channels_; ++ch) {
                        out[static_cast<size_t>(i) * output_channels_ + ch] = v;
                    }
                } else {
                    out[i] = v;
                }
            }
            ESP_ERROR_CHECK_WITHOUT_ABORT(esp_codec_dev_write(output_dev_, out.data(), out.size() * sizeof(int32_t)));
            return samples;
        }
        if (output_channels_ > 1) {
            // xiaozhi 全链路产出单声道 PCM；双声道输出时复制到 L/R 两路，
            // 否则样本数不匹配会导致 I2S 欠载/杂音。
            std::vector<int16_t> stereo(static_cast<size_t>(samples) * output_channels_);
            for (int i = 0; i < samples; ++i) {
                for (int c = 0; c < output_channels_; ++c) {
                    stereo[static_cast<size_t>(i) * output_channels_ + c] = data[i];
                }
            }
            ESP_ERROR_CHECK_WITHOUT_ABORT(esp_codec_dev_write(
                output_dev_, stereo.data(), stereo.size() * sizeof(int16_t)));
        } else {
            ESP_ERROR_CHECK_WITHOUT_ABORT(esp_codec_dev_write(output_dev_, (void*)data, samples * sizeof(int16_t)));
        }
    }
    return samples;
}
