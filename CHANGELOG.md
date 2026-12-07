# 更新日志

自 v2.0 起，仓库根目录即 ESP-IDF 工程；v1.x（Arduino / PlatformIO）保留在 `monticlass-v1` 分支，
最后一次发布为 V1.3.3。

## v2.1

**数据上报全面迁移到 MQTT，并支持平台通过 MQTT 下发执行器与阈值控制。**

### MQTT 上报（替代 HTTP 上报）

- 引入 `espressif/mqtt` 与 `espressif/cjson` 组件；`components/reporter` 重写为 MQTT 客户端，
  连接平台内置 Broker（TCP 1883，KeepAlive 60 s，QoS 1，5 s 重连退避）。
- 用户名与 ClientID 均为设备 ID（`esp32s3-<MAC>`），满足 Broker 的主题隔离要求。
- 主题：`mc/{id}/report`（环境数据，默认 10 s）、`mc/{id}/actuator`（执行器状态，变化即发）、
  `mc/{id}/online`（retained `1`/`0`，`0` 作为遗嘱）、`mc/{id}/cmd_ack`（指令回执）。
- 报文字段与平台文档一致：`device_id`、`ts`、`light1/light2`、`light1_adc/light2_adc`、`aqi`、
  `temperature`、`humidity`、`presence`、`fan_rpm`，另附带 `pressure`；无 RTC 时省略 `ts`。
- 删除 HTTP/HTTPS 上报、Token、心跳周期与回调日志，以及 `/api/reporting*` 接口与 `tools/report_sink.py`。

### MQTT 指令下发

- 订阅 `mc/{id}/cmd`，支持字段：`led1/led2/led3`、`fan_percent`、`servo_angle`、`buzzer`，
  以及扩展的 `thresholds` 对象（`outdoor/hold/aqi/temperature/humidity/fan_timeout/light_timeout/start/end`）。
- 执行后回执 `cmd_ack`（原样带回 `id`，失败时附带 `err`），并立即发布一条 `actuator` 状态。
- 数值自动钳位（百分比 0–100，舵机 0–180），非法 JSON 忽略并记录日志。

### 设置页

- 首页「数据上报」卡片改为「MQTT 上报」：Broker 地址、端口、接入密码（留空保留已保存值）、
  上报间隔；显示连接状态、已发布条数与主题；提供“立即发布一次”。
- 新接口：`GET /api/mqtt`、`POST /api/mqtt`、`POST /api/mqtt/publish`。

## v2.0

**从 Arduino/PlatformIO 迁移到 ESP-IDF，并按新硬件重做传感器、执行器与前端。**

### 仓库与构建

- ESP-IDF 工程由 `esp-idf/` 提升为**仓库根目录**，`idf.py build` / `./build.sh` 直接在根目录执行；
  Arduino 的 `src/`、`include/`、`platformio.ini`、`data/cert`、`lib/`、`test/` 已从主线移除，
  历史版本见 `monticlass-v1` 分支。
- 组件化拆分：`app_core / sensors / actuators / env_control / timekeeper / ui / net_portal / reporter / u8g2`。
- 新增 `build.sh`：自动探测 EIM 安装、加载 IDF 环境后调用 `idf.py`，终端与 IDE 共用同一入口。
- 新增 `tools/`：字体裁剪（`trim_u8g2_fonts.py`）、OpenOCD 启动（`openocd_s3.sh`）、
  AHT 取证脚本（`gdb_aht10.gdb`）、上报接收端（`report_sink.py`）、无硬件 WebUI 演示。
- GitHub Actions 改为 ESP-IDF 构建（`espressif/esp-idf-ci-action`，v6.0.2 / esp32s3），
  打 `v*` 标签自动发布 Releases，附 app / bootloader / 分区表 / ELF 与 SHA256。
- VS Code 调试配置：`gdbtarget` + `request: "attach"` 连接 OpenOCD（内置 USB-JTAG，`303a:1001`），
  烧录仍走 CH343（`/dev/ttyACM0`）；不依赖本地 `gdbserver`。

### 传感器

- **温湿度 AHT10 → AHT20 兼容层**：自动尝试 `0xE1`（AHT10）与 `0xBE`（AHT20/21/30）校准命令，
  再用一次真实测量确认；湿度字段支持 **16 位 / 20 位自适应**（部分"标称 AHT10"的模块实为 16 位湿度），
  首次解码成功即锁定并在日志标注 `hum=16bit|20bit`。
- **新增 BMP280 气压**：`0x76/0x77` 自动探测，兼容 BME280（ID 0x60）；读取 24 字节出厂校准，
  按 Bosch 数据手册做 64 位整数补偿，输出 hPa（300–1100 校验）。数据进入 `/api/status`、
  上报 JSON 与 OLED 轮播页；未接模块时显示 `--`，不影响其它功能。
- **光照改为 TEMT6000**：供电 3.3 V，AO 仍接 GPIO7（室内）/ GPIO6（室外）；
  极性由"越暗越高"改为"越亮越高"（`LIGHT*_DARK_IS_HIGH = false`）。
- I2C 共享总线重构：OLED 与 AHT 共用 `I2C0`（GPIO17/18），由 `app_core/i2c_bus.c` 统一创建；
  内部上拉已开启，兼容无板上电阻的模块。
- MQ135 保留预热 180 s + 末段 60 s 建基线 + 相对 AQI 估算。

### 执行器

- **风扇换为 AVC DBTA0420B2U（4 线：PWM + TACH）**：MCPWM group 1、25 kHz，占空比 0–100%；
  GPIO41 下降沿中断测速（默认 2 脉冲/转，500 ms 窗口），页面与 `/api/actuator` 显示实测 RPM。
- 100% 占空比改为"强制高电平"输出，修正比较值等于周期时输出抖动导致的满速上不去。
- 自动模式加回差：告警消失后继续运行 15 s、启动后至少运行 5 s、停机前降到 40%，避免阈值抖动反复启停。
- 新增 TACH 诊断：连续 5 s 有转速指令却无脉冲时打印提示，`/api/actuator` 暴露 `fanTach`（累计边沿）
  与 `fanDuty`（0–800）。
- **LED 改为 5 V 灯带**：移除按 3 V 灯珠设置的 2.5 V 平均电压限幅，100% 即满占空比（1023/1023）。
- 蜂鸣器改用 100% 占空比表示静音，消除 LEDC 与 GPIO 驱动争用 GPIO9 的告警。

### 本地界面

- **移除 EC11 旋钮**（GPIO4/5/8 空出），OLED 改为 **6 页自动轮播**：
  温度 → 湿度 → 室内光照 → 室外光照 → 空气质量 → 气压，每 3 秒翻页。
- 版式改为大字号：13 px 反白标题条 + `logisoso38` 数字（超宽自动降级 32 px）+ 底部页码方块；
  指标告警时标题条右侧出现实心标记；新增字库仅约 1 KB。
- 阈值编辑全部迁移到 WebUI，设备端不再有设置页与网络信息页。

### 网络与服务

- **移除 443 端口的本地 HTTPS API 与设备自签 CA**：删除 `https_api` 组件、`/tls/ca.crt` 路由、
  `local_tls` NVS 命名空间与 `httpsReady/httpsUrl/localCaUrl` 字段；对外开放仍只有 80 端口。
- **WebUI 按 Notion 风格重绘**：米纸 `#f7f6f3` / 墨色 `#37352f` / 1 px hairline `#e9e7e4` /
  4 px 圆角 / 无阴影无位移；240 px 侧边栏 + 白纸正文；三档响应式（1100 / 900 / 640 px）。
  表单改为"说明在左、控件限宽"的行式布局，按钮右对齐；数据网格自适应列数。
- 上报改用 `esp_http_client` + IDF 内置根证书包；新增 `pressure` 字段，`humidity` 在无效时省略。

### 修复

- **RTC（PCF8563T）在 IDF 下不可用**：Arduino 核心会无条件打开 I2C 内部上拉，移植时被关掉导致总线浮空；
  已恢复内部上拉，并将采样改为 1 s 缓存 + 缺失 10 s 退避（避免每轮主循环阻塞 20 ms）。
  无 RTC 时自动回退到 NTP/系统时间，自动调光与上报时间戳照常工作。
- NTP 成功后不再被 30 s 超时逻辑反复重启（曾每 45 s 重新校时）。
- 温度与湿度分开校验：湿度通道异常时保留温度，湿度显示 `--`、上报省略该字段。
- 修正 WebUI 按钮在浅色背景上的可见性、系统信息项内边距被 `.grid > div` 覆盖、阈值页滑块行排版。

### 兼容性

- NVS 命名空间与键名（`envboard/thresholds`、`wifi_config`、`time_config`、`buzzer_cfg`、`report_cfg`）
  与 v1 完全一致，`Thresholds` 结构体 32 字节布局不变，可直接沿用已保存配置。
- REST 接口路径与字段保持兼容，仅删除 HTTPS 相关字段、新增 `pressure` / `fanRpm` / `fanTach` / `fanDuty`。
- 本地 CA 与 443 服务不再提供；如需旧行为请使用 `monticlass-v1` 分支（V1.3.3）。

### 已知限制

- 4 线风扇的 PWM 引脚为 3.3 V 推挽输出。若某型号风扇要求 5 V 逻辑，需外接电平转换，
  并在 `fan.c` 打开 `FAN_PWM_OPEN_DRAIN` / `FAN_PWM_INVERTED` 之一（宏注释里写明适用条件）。
- 兼容片 AHT 的湿度位宽只在首次解码时锁定；若中途换用不同位宽的模块需重启。
