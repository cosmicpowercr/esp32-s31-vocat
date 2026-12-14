# ESP-VoCat S31（喵伴）Factory Test 板型

`espressif/esp-vocat-s31-test` 是 ESP32-S31 喵伴的工厂测试专用板型。固件上电后不启动小智应用，而是直接运行 8 项硬件测试并停留在结果页。

完整的编译、烧录、测试项目和判定方式请见仓库根目录的 [README.md](../../../../README.md)。

## 测试项

1. SD 卡（挂载 + 写入/读回校验）
2. 扬声器（播放 1 kHz 测试音）
3. 麦克板 LED（GPIO11，屏幕按钮判定）
4. 双麦克风（采集左右声道 RMS）
5. 屏幕（显示笑脸，屏幕按钮判定）
6. 摄像头（拍照并预览）
7. 电池（BQ27220，I2C 0x55）
8. IMU（默认跳过）

## 配置要点

`config.json` 中追加了以下 sdkconfig 选项：

- `CONFIG_FACTORY_TEST=y`：启用工厂测试入口，跳过小智主流程
- `CONFIG_USE_DEFAULT_MESSAGE_STYLE=y`：使用 LVGL 默认消息样式，提供 PASS / FAIL / CAMERA 按钮
- `CONFIG_FLASH_DEFAULT_ASSETS=y`：使用默认资源
- `CONFIG_CAMERA_SC101IOT=y`、`CONFIG_CAMERA_XCLK_USE_LEDC=y`：摄像头配置
- `CONFIG_BT_ENABLED=n`、`CONFIG_WAKE_WORD_DISABLED=y`：关闭蓝牙和唤醒词
- `CONFIG_ESP_SYSTEM_ALLOW_RTC_FAST_MEM_AS_HEAP=n`

默认不启用 `CONFIG_FACTORY_TEST_IMU`，因为 BMI270 的 I2C 地址 `0x68` 与摄像头 SCCB 冲突，IMU 测试目前也未实现。

## 硬件与引脚

见 [config.h](config.h)。要点：

- I2C：SDA=GPIO1，SCL=GPIO0（codec / 触摸 / 摄像头 SCCB 共用）
- I2S：BCLK=16，WS=18，DOUT=35（→codec），DIN=19（←codec），PA=2，无 MCLK
- 电源使能：LCD=GPIO9（低有效）、CAM=GPIO10（低有效）、CODEC=GPIO17（高有效）
- QSPI 屏：SCLK=39，D0=38，D1=44，D2=37，D3=45，DC=40，CS=43，RST=60，BL=46
- 触摸：CST816S，自动探测 I2C 地址 `0x15` / `0x2A`
- 摄像头 DVP：D0..D7=57/49/50/48/56/55/54/47，PCLK=51，HREF=53，VSYNC=8，XCLK=52（20MHz）
- SD 卡（1-bit）：CLK=24，CMD=25，D0=20（暂定，待确认）
- 麦克板 LED=GPIO11，BOOT 键=GPIO61

## 相关文件

- [factory_test.cc](factory_test.cc)：测试流程与各测试项判定
- [factory_test.h](factory_test.h)：工厂测试入口声明
- [esp_vocat_s31_test.cc](esp_vocat_s31_test.cc)：板级初始化、触摸和摄像头
- [config.json](config.json)：板型与 sdkconfig 选项
