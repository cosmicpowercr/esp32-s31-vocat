# ESP32-S31 VoCat（喵伴）· 工厂测试固件

本分支 `feature/s31-factory-test` 提供 ESP32-S31 喵伴的独立工厂测试固件，板型为 `espressif/esp-vocat-s31-test`。目标硬件为乐鑫官方开源的 **ESP-VoCat-S31-CoreBoard-V1.0**（`ESP32-S31-WROOM-1`，16MB Flash + 16MB PSRAM）。

固件上电后不启动小智语音主流程，而是直接执行 8 项硬件测试，适合产线或发货前点检。测试结束后停留在结果页，不会进入配网或语音对话。普通小智固件请使用 `espressif/esp-vocat-s31` 板型（`s31-vocat` 分支）。

## 编译

需要 ESP-IDF **v6.1 及以上**，target 为 `esp32s31`（本仓库在 IDF master 6.2.0 上验证）。

推荐使用 `scripts/build.py`。它会按该板型的 `config.json` 自动写入工厂测试所需的 sdkconfig 选项（启用 `CONFIG_FACTORY_TEST=y`、关闭蓝牙和唤醒词、启用默认消息样式与 SC101IOT 摄像头等）：

```bash
source ~/esp/esp-idf-master/export.sh
cd ~/Gitlab/xiaozhi-esp32
python3 scripts/build.py espressif/esp-vocat-s31-test
```

构建完成后会生成：

- `build/xiaozhi.bin`：应用固件
- `build/merged-binary.bin`：包含 bootloader、分区表、应用和默认资源的合并镜像

手工编译时，除了在 `idf.py menuconfig` 中选择：

- `Xiaozhi Assistant -> Board Type -> Espressif ESP-VoCat S31 (喵伴) Factory Test`
- `Xiaozhi Assistant -> Factory test firmware`

还需要按 `main/boards/espressif/esp-vocat-s31-test/config.json` 的 `sdkconfig_append` 打开其余选项，尤其是 `CONFIG_USE_DEFAULT_MESSAGE_STYLE=y`、`CONFIG_FLASH_DEFAULT_ASSETS=y`、`CONFIG_CAMERA_SC101IOT=y`、`CONFIG_CAMERA_XCLK_USE_LEDC=y`、`CONFIG_BT_ENABLED=n`、`CONFIG_WAKE_WORD_DISABLED=y` 和 `CONFIG_ESP_SYSTEM_ALLOW_RTC_FAST_MEM_AS_HEAP=n`，然后执行 `idf.py build`。

## 烧录

构建完成后直接烧录并查看串口日志：

```bash
idf.py -p <串口> flash monitor
```

也可以直接烧录合并镜像（示例串口为 `COM21`）：

```bash
python -m esptool --chip esp32s31 -p COM21 -b 921600 write_flash 0x0 build/merged-binary.bin
```

USB 串口建议使用 921600 波特率。手工按分区烧录时，地址为：

```
0x2000    bootloader/bootloader.bin
0x8000    partition_table/partition-table.bin
0xd000    ota_data_initial.bin
0x20000   xiaozhi.bin
0x800000  generated_assets.bin
```

## 测试项目

烧录后复位即自动开始测试，屏幕按 `1/8` ~ `8/8` 显示当前进度。各项测试内容与判定方式如下：

| 序号 | 测试项 | 测试内容 | 判定方式 |
| --- | --- | --- | --- |
| 1/8 | SD 卡 | 以 SDMMC 1-bit 模式挂载 `/sdcard`，写入 `factory_test.txt`，再读回校验并删除 | 挂载成功且读写内容一致为 PASS；未插卡或引脚不通为 FAIL |
| 2/8 | 扬声器 | 以音量 80 播放 2 秒 1 kHz 正弦测试音 | 播放后固定记录为 PASS，声音是否正常需人工听音确认 |
| 3/8 | 麦克板 LED | 闪烁麦克板 LED（GPIO11），屏幕显示 PASS / FAIL 按钮 | 60 秒内由操作员点击判定；超时记为 FAIL |
| 4/8 | 双麦克风 | 一边通过扬声器播放 1 kHz 测试音，一边读取 ES8389 左右声道采样 2 秒，计算各声道 RMS | 左、右声道 RMS 均大于 200 为 PASS |
| 5/8 | 屏幕 | 绘制笑脸图案并显示“Did you see this smiley?”，等待操作员点击 PASS | 点击 PASS 为 PASS；60 秒未点击为 FAIL（无单独 FAIL 按钮） |
| 6/8 | 摄像头 | 点击 CAMERA 后调用 `Capture()` 拍照，并在屏幕上预览约 5 秒 | `Capture()` 成功为 PASS；60 秒未点击为 FAIL |
| 7/8 | 电池 | 通过 I2C 地址 `0x55` 读取 BQ27220 的电压（寄存器 `0x08`）和电量（寄存器 `0x2C`） | 电压在 2500 mV ~ 4500 mV 之间为 PASS，屏幕同时显示 mV 和百分比 |
| 8/8 | IMU | 默认不执行，屏幕显示 `SKIPPED (I2C 0x68 conflict)` | 默认按 SKIPPED 计入 PASS；即使打开 `CONFIG_FACTORY_TEST_IMU`，当前代码也只会记录 FAIL（尚未实现） |

全部测试结束后，屏幕显示绿色 `ALL PASS` 或红色 `FAIL` 结果页，并列出每一项的 PASS/FAIL；串口日志也会输出同样结果。结果页不会自动退出，复位开发板可重新跑一遍。

操作时注意：

- SD 卡测试是第一项，需要在上电或复位前插好卡。
- LED、屏幕和摄像头测试依赖触摸屏按钮；触摸无响应时这些项目会因超时判定失败。
- 默认配置关闭蓝牙和唤醒词，测试过程不需要 Wi-Fi 或网络。

## 硬件与关键引脚

| 模块 | 型号 / 引脚 |
| --- | --- |
| 主控 | ESP32-S31-WROOM-1，Wi-Fi 6 + BT 5.4，16MB Flash / 16MB PSRAM |
| 屏幕 | ST77916 QSPI 360×360：SCLK 39、D0-D3 38/44/37/45、DC 40、CS 43、RST 60、BL 46 |
| 触摸 | CST816S：I2C 自动探测 `0x15` / `0x2A`，INT 42 |
| 音频 | ES8389：I2C `0x20`、BCLK 16、WS 18、DOUT 35、DIN 19、PA 2；无 MCLK |
| 电源 | LCD_3V3 GPIO9（低有效）、CAM_3V3 GPIO10（低有效）、CODEC_3V3 GPIO17（高有效） |
| 摄像头 | SC101IOT DVP：D0-D7 57/49/50/48/56/55/54/47、PCLK 51、HREF 53、VSYNC 8、XCLK 52（20MHz），SCCB 复用 I2C |
| I2C | SDA GPIO1、SCL GPIO0（codec / 触摸 / 摄像头 SCCB 共用） |
| SD 卡 | SDMMC 1-bit：CLK 24、CMD 25、D0 20（待按实际板卡确认） |
| 其他 | 麦克板 LED GPIO11、BOOT 键 GPIO61 |

完整定义见 [`main/boards/espressif/esp-vocat-s31-test/config.h`](main/boards/espressif/esp-vocat-s31-test/config.h)，测试流程实现在 [`factory_test.cc`](main/boards/espressif/esp-vocat-s31-test/factory_test.cc)。

## 已知限制

- IMU（BMI270）测试尚未实现，默认跳过；BMI270 的 `0x68` 地址与 SC101IOT 摄像头 SCCB 冲突。
- SD 卡测试引脚（GPIO24/25/20）目前是暂定值，若与实际板卡不一致，测试会判定 FAIL。
- 扬声器测试没有麦克风回采判定，结果固定为 PASS，需要人工确认声音。
- 工厂测试固件的屏幕、LED、摄像头项目需要触摸操作，触摸无响应时无法完成。
