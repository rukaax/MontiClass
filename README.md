# MontiClass · v2（ESP-IDF）

教室环境监测器的 ESP-IDF 实现。**自 v2.0 起仓库根目录就是 ESP-IDF 工程**：
不再包含 Arduino/PlatformIO 代码，`idf.py` 直接在本目录构建。

- 目标芯片：ESP32-S3（16 MB Flash / 8 MB OPI PSRAM）
- 框架：ESP-IDF v6.0.2
- 入口：`main/main.c` 的 `app_main()`
- 旧版本：Arduino/PlatformIO 实现保留在 **`monticlass-v1` 分支**（最后发布 V1.3.3）

## 功能对照

重构没有删减任何功能，逐项对应关系如下（详细行为见根目录 README）：

| 功能 | v1（Arduino/PlatformIO） | v2（ESP-IDF，本仓库） |
| --- | --- | --- |
| 两路 TEMT6000 + MQ135 ADC | `analogRead` / `analogReadMilliVolts` | `adc_oneshot` + `adc_cali` 曲线拟合（`components/sensors/adc_input.c`） |
| MQ135 预热、基线、相对 AQI | `src/main.cpp` `SensorHardware` | `components/sensors/sensor_math.c` |
| AHT10 温湿度 | Adafruit `DHT` 库（原 DHT11 单总线） | 自写 I2C 驱动，地址 0x38，与 OLED 共用 I2C0（`components/sensors/aht10.c`） |
| LD2402 人体存在 | `digitalRead` | `gpio_get_level` |
| 三路 5V LED 调光 | `ledcSetup/ledcWrite`（3 个通道/定时器） | `driver/ledc.h`，通道 1/2/3 + 定时器 1/2/3，满占空比=5V 全亮 |
| AVC 4 线风扇 | 旧版 `driver/mcpwm.h` + L9110H | 新版 `mcpwm_prelude`（group 1，25 kHz）+ TACH 转速反馈（`fan_rpm()`） |
| SG90 舵机 | 旧版 `driver/mcpwm.h` | 新版 `mcpwm_prelude`（group 0，50 Hz，500–2500 µs） |
| 蜂鸣器 | `tone()/noTone()` | LEDC 通道 0（2.4 kHz）+ `ledc_stop()` 空闲高电平 |
| 本地显示 | EC11 旋钮 + 4 行监测页 + 设置页 | **无旋钮**：OLED 自动轮播 6 页大字号数据（硬朗风格），阈值只在 WebUI 改 |
| SSD1306 OLED | U8g2 + Arduino 硬件 I2C 后端 | U8g2 + 自写字节回调（`i2c_master`），字体裁剪后编入固件 |
| 配网二维码 | `esp_qrcode`（Arduino 包） | `espressif/qrcode` 组件（同一份 qrcodegen） |
| PCF8563T RTC | `Wire`（总线 1） | `i2c_master`（I2C_NUM_1） |
| NTP 校时 | `configTime` + `sntp_set_time_sync_notification_cb` | `esp_sntp` API（同一条状态机） |
| NVS 配置 | `Preferences` | `nvs_flash` 原生 API，命名空间/键名/阈值二进制格式全部沿用 |
| WebUI + REST API | `WebServer`（80 端口） | `esp_http_server`，页面用 `EMBED_FILES` 编入 |
| 数据上报 | 手写 socket + 手动解析 HTTP 响应 | **MQTT**（espressif/mqtt）：report / actuator / online，支持指令下发与回执 |
| 系统日志 | 48 条内存环形缓冲 | 相同容量与 JSON 格式，另加 `ESP_LOGI` 输出 |

## 目录结构

```text
MontiClass/
├── CMakeLists.txt              # 工程入口（project monticlass）
├── build.sh                    # 构建入口：自动加载 IDF 环境，可传给 IDE 调用
├── sdkconfig.defaults          # 16MB Flash / OPI PSRAM / 上报用的根证书包
├── partitions.csv              # nvs + phy_init + 4MB factory
├── main/
│   ├── main.c                  # app_main：初始化顺序与主循环
│   ├── CMakeLists.txt
│   └── idf_component.yml       # 依赖 espressif/qrcode
└── components/
    ├── app_core/               # 引脚表、日志、NVS 配置、表单解析、通用工具
    ├── sensors/                # ADC、AHT10、TEMT6000/AQI 换算、采集调度
    ├── actuators/              # LED、风扇、舵机、蜂鸣器、调试指令
    ├── env_control/            # 阈值判定、负荷归一化、自动控制策略
    ├── timekeeper/             # PCF8563T 驱动与 NTP 状态机
    ├── ui/                     # OLED 轮播页、U8g2 适配与大字号字体
    ├── net_portal/             # Wi-Fi 配网、Captive DNS、WebUI 与全部 REST 路由
    ├── reporter/               # MQTT 上报（report / actuator / online）、指令下发与回执
    └── u8g2/                   # U8g2 官方图形库（裁剪字体后内置）
├── tools/                      # 字体裁剪、OpenOCD 启动、GDB 取证脚本
└── .github/workflows/          # CI：构建 + 打 tag 自动发布
```

### 组件职责划分

- **app_core**：`board_pins.h` 是全部 GPIO 的唯一来源；`config_store.c` 负责阈值（含
  ENV5/ENV6/ENV7 旧格式迁移）、Wi-Fi 凭据、NTP 服务器、蜂鸣器开关的持久化。
- **sensors**：只负责采集与换算，不做任何阈值判断。
- **actuators**：只负责输出，内部带递归互斥锁，允许 HTTP 任务与主循环并发访问。
- **env_control**：所有业务规则（告警位、负荷、灯光/风扇/舵机目标）集中在此。
- **net_portal / reporter**：只做协议与状态机，策略交给 env_control。

## 构建与烧录

### 1. 准备 ESP-IDF

安装 ESP-IDF v5.3 或更高版本（本项目在 v6.0.2 上验证），并在每个终端先激活环境：

```bash
. $HOME/esp/esp-idf/export.sh
# 或使用 EIM 安装的激活脚本，例如：
# . $HOME/.espressif/tools/activate_idf_v6.0.2.sh
```

### 2. 编译

推荐用仓库自带的入口脚本，它会先补齐 IDF 环境再调用 `idf.py`，**不需要手动 source**：

```bash
./build.sh                    # 等价于 idf.py build
./build.sh env                # 出问题时先跑这个：打印实际使用的 cmake / ninja / python
```

也可以按传统方式手动激活后执行：

```bash
. $HOME/esp/esp-idf/export.sh   # 或 . $HOME/.espressif/tools/activate_idf_v6.0.2.sh
idf.py set-target esp32s3       # 首次执行，会读取 sdkconfig.defaults
idf.py build
```

构建过程会通过 `idf_component.yml` 从组件仓库拉取 `espressif/qrcode`（首次需要联网），
其余代码全部在本仓库内，无需额外下载。

### 3. 烧录与监视

```bash
./build.sh -p /dev/ttyUSB0 flash monitor
# 或：idf.py -p /dev/ttyUSB0 flash monitor
# Windows: ./build.sh -p COM3 flash monitor
```

`idf.py flash` 会按 `partitions.csv` 同时写入 bootloader、分区表和 4 MB 应用镜像。
需要单独烧写时，产物位于 `build/monticlass.bin`（应用）、`build/bootloader/bootloader.bin`
和 `build/partition_table/partition-table.bin`。

### 3.1 报错 `cmake was not found` / `esptool.py is missing`（VS Code / CLion）

**这个报错不是"系统没装 cmake"**：本机 `/usr/bin/cmake`（3.31）与 IDF 自带的
`~/.espressif/tools/cmake/4.0.3/bin/cmake` 都在。它只说明**这条构建命令没有在 ESP-IDF 环境里执行**。

#### VS Code + ESP-IDF 扩展（2.3.x）

扩展 2.3 已不再使用 `idf.espIdfPath` / `idf.toolsPath` / `idf.customExtraPaths`，而是完全依赖
**EIM 的 `eim_idf.json` + 当前选中的 setup**（`idf.currentSetup`）。`idf.currentSetup` 为空时，
扩展拿不到任何环境，`cmake`、`ninja`、`esptool.py` 全部判定为缺失——日志里表现为
`IdfToolNotFound` / `EsptoolNotAccessible`，并且 `getEnvVariablesFromActivationScript` 报
`path argument must be of type string. Received undefined`。

因此必须：**以仓库根目录作为工作区打开**，并让 `.vscode/settings.json` 指向本机的 EIM 安装：

```jsonc
{
  "idf.eimIdfJsonPath": "/home/rukaax/.espressif/tools/eim_idf.json",
  "idf.currentSetup": "/home/rukaax/.espressif/v6.0.2/esp-idf"
}
```

改完执行 `Ctrl+Shift+P ▸ Developer: Reload Window`。验证方式：

- 命令面板 `ESP-IDF: Doctor Command`，`cmakeInEnv`、`ninjaInEnv` 应为 true；
- 或命令面板 `ESP-IDF: Configure ESP-IDF Extension`，选择已有安装 `v6.0.2`（等价于写上面两行）。

换 IDF 版本/换机器时，把 `idf.currentSetup` 改成 `eim_idf.json` 里 `idfInstalled[].path` 的值即可。

#### 终端

| 场景 | 处理 |
| --- | --- |
| 终端里 `idf.py build` 报错 | 该终端没激活环境。直接改用 `./build.sh`（脚本会自动加载），或先 `. ~/.espressif/tools/activate_idf_v6.0.2.sh` |
| 想确认工具路径 | `./build.sh env`，正常输出应含 `cmake = .../.espressif/tools/cmake/4.0.3/bin/cmake`、`ninja = .../1.12.1/ninja`、`ESP-IDF v6.0.2` |
| 新开终端没有 `idf.py` | 已在 `~/.bashrc` 末尾加入幂等的 IDF 激活块（`# >>> ESP-IDF v6.0.2 (EIM) >>>`），重开终端即可 |

#### CLion

CLion 的原生 CMake 集成不适合直接驱动 IDF 工程（它不会调用 `idf.py`，二次 configure 还会与
`build/` 里的缓存冲突）。推荐组合：

1. 把**仓库根目录**作为项目打开（工程入口 `CMakeLists.txt` 就在根目录）；
2. `Settings ▸ Build, Execution, Deployment ▸ CMake ▸ CMake executable` 选
   `~/.espressif/tools/cmake/4.0.3/bin/cmake`（或 CLion 自带版本），Toolchain 选 `System`；
3. 构建与烧写用 Run Configuration 调用 `./build.sh`（Working directory 指向仓库根目录，
   参数如 `build` 或 `-p /dev/ttyUSB0 flash monitor`）；
4. 想要补全/跳转：`./build.sh` 会生成 `build/compile_commands.json`，
   执行 `ln -s build/compile_commands.json compile_commands.json` 后用
   `File ▸ Open` 作为 Compilation Database 打开即可。

### 3.2 断点调试（VS Code + S3 内置 USB-JTAG）

本板同时枚举出两个 USB 设备：

| 设备 | 用途 |
| --- | --- |
| `1a86:55d3` CH343 | 烧录与串口日志（`/dev/ttyACM0`，115200） |
| `303a:1001` Espressif USB JTAG/serial | 断点调试（OpenOCD，端口 3333） |

准备（各一次）：

1. **udev 规则**，否则 OpenOCD 报 `LIBUSB_ERROR_ACCESS`：

   ```bash
   sudo tee /etc/udev/rules.d/99-espressif-jtag.rules >/dev/null <<'EOF'
   SUBSYSTEM=="usb", ATTR{idVendor}=="303a", MODE="0666", GROUP="plugdev"
   EOF
   sudo udevadm control --reload-rules && sudo udevadm trigger
   ```

2. **`.vscode/launch.json` 必须用 `request: "attach"`**。`gdbtarget` 适配器在 `launch` 模式下会
   无条件 spawn 本地 `gdbserver`，Linux 上没有该程序，会报 `spawn gdbserver ENOENT`；
   ESP 的 gdbserver 是 OpenOCD，由扩展的 `runOpenOCD: true` 启动，GDB 只需
   `target remote localhost:3333`。

仓库已提供两个配置：

- `ESP-IDF: Attach (OpenOCD + GDB)` —— 直接连，不烧录；
- `ESP-IDF: Build, Flash then Attach` —— 先 build+flash+monitor 再进调试。

按 F5 后应看到 `connected to target using provided connectCommands` 并停在 `app_main`。
调试期间 CPU 会被 halt（Wi-Fi、OLED 暂停），`Shift+F5` 退出后恢复运行。

### 4. 首次配网与验收

与 Arduino 版完全一致：

1. 没有已保存 Wi-Fi 时，设备创建无密码热点 **`RX-Classroom-demo`**，OLED 显示二维码；
2. 连接热点后访问 <http://192.168.4.1/>，在“网络连接”页选择 2.4 GHz 路由器；
3. 联网后通过串口日志或 WebUI「系统信息」页获取 IP，访问 `http://<设备IP>/`；
4. 依次检查“时间与 NTP”“系统设置”里的自动控制、手动控制与 AI 决策，等待 MQ135 约 3 分钟预热。

## 硬件变更（相对 Arduino 版）

本版本按当前实物把两处传感器换掉了，**其余接线不变**：

| 位置 | 原方案 | 现方案 | 接线 |
| --- | --- | --- | --- |
| 温度 / 湿度 | DHT11（单总线） | **AHT10（I²C，0x38）**，兼容同地址的 AHT20/21/30 | 与 OLED **共用 I2C0**：SDA→GPIO17、SCL→GPIO18、VCC→3.3 V、GND→GND；GPIO16 不再使用，可空出 |
| 室内 / 室外光照 | 光敏电阻模块（越暗电压越高） | **TEMT6000（越亮电压越高）** | AO 仍接 GPIO7（室内）/ GPIO6（室外），VCC→3.3 V，无需改分压 |
| 通风风扇 | L9110H + 直流电机（正反转） | **AVC DBTA0420B2U 4 线风扇** | PWM→GPIO42（25 kHz）、TACH→GPIO41、V+→12 V、GND→与 ESP32 共地；**不再使用 L9110H，也不再支持反转** |

`board_pins.h` 中已改为：

```c
#define kAht10Address 0x38   // 不再有 kDht11
```

`components/sensors/include/sensor_math.h` 中光照极性已按 TEMT6000 调整：

```c
#define LIGHT1_DARK_IS_HIGH false
#define LIGHT2_DARK_IS_HIGH false
```

注意事项：

1. **AHT10 与 OLED 同一条 I²C 总线**，两者地址不同（0x38 / 0x3C）不冲突；该总线需要 3.3 V 上拉（OLED 模块通常自带 4.7 kΩ，AHT10 模块一般也带）。
2. 若 AHT10 实际接在 RTC 那条总线（GPIO47/48）或别的引脚，只需修改 `components/app_core/i2c_bus.c` 里的 `sda_io_num` / `scl_io_num`，或把 `aht10_init()` 改挂到对应总线。
3. 光照百分比仍是"相对亮度 0–100"，但含义变了：现在是**越亮读数越大**（TEMT6000 线性输出），阈值 50% 对应约一半量程。
4. AHT10 量程 -40–85 °C / 0–100 %RH，精度 ±0.3 °C / ±2 %RH；原温度告警阈值 30 °C、湿度 60 % 可直接沿用。
   市面不少"标称 AHT10"的模块其**湿度字段是 16 位**（温度仍是 20 位）。驱动会按 20 位解码，
   越界时自动改用 16 位并锁定，日志打印 `hum=16bit`；两种模块无需改代码。
   驱动会自动区分 AHT10 与 AHT20/21/30（校准命令 0xE1 / 0xBE 各试一次），启动日志会打印 `model=`；
   若 0x38 有应答但读不到数据，串口每 10s 会打印一次 `[AHT10] ... raw=..` 便于定位。
5. 上报 JSON 字段（`temperature` / `humidity`）与 WebUI、OLED 显示均未变，接收端无需调整。
6. 4 线风扇的 PWM 输入是**低电平有效/开漏**结构，3.3 V GPIO 直接驱动即可；`TACH` 为开漏输出，
   代码里已开内部上拉（风扇线较长时建议外加 4.7–10 kΩ 上拉到 3.3 V）。
7. 转速换算默认 **2 脉冲/转**（`FAN_TACH_PULSES_PER_REV`）。若 WebUI 显示转速正好是实际的
   一半或两倍，把 `components/actuators/fan.c` 里该宏改成 1 或 4。
8. 4 线风扇没有方向控制：WebUI 只保留“启动/停止”，`/api/actuator` 的 `fanDirection` 恒为 1，
   并发回新增字段 `fanRpm`；`fan_direction=-1` 仍被接受但等同正转，避免旧脚本报错。

## 已移除的功能

本版本**不提供** 443 端口的局域网 HTTPS API，也不再在设备上生成/保存本地 CA 证书：

- 原 `esp_https_server` 服务、`/tls/ca.crt` 下载与 `local_tls` NVS 命名空间已删除；
- `/api/status` 不再返回 `httpsReady` / `httpsUrl` / `localCaUrl` 字段；
- 访问 443 会直接连接失败（NVS 里旧的 `local_tls` 数据不会被读取，可用 `idf.py erase-flash` 一并清除）；
- **数据上报已改为 MQTT**（TCP 1883，明文），不再使用 HTTP/HTTPS 推送，详见下文「MQTT 接入」。

## MQTT 接入（v2.1 起）

设备通过 MQTT 接入 MontiClass 平台内置 Broker（TCP 1883，明文；公网部署请在前面加 TLS 代理）。

| 项目 | 值 |
| --- | --- |
| 用户名 / ClientID | **设备 ID**（`esp32s3-<MAC>`，与 Wi-Fi MAC 一致），Broker 按用户名做主题隔离 |
| 密码 | 平台「MQTT 配置」页的统一接入密钥（在 WebUI「MQTT 上报」卡片填写） |
| KeepAlive | 60 s；断线由客户端自动重连（5 s 退避） |
| QoS | 上报 1，在线状态 1（retained） |

主题契约（前缀 `mc`）：

| 主题 | 方向 | 说明 |
| --- | --- | --- |
| `mc/{id}/report` | 设备 → 平台 | 环境数据，默认 10 s 一条，字段见平台文档 4.1（另含 `pressure`） |
| `mc/{id}/actuator` | 设备 → 平台 | 执行器状态，内容变化时发布 |
| `mc/{id}/online` | 设备 → 平台 | retained，`1` 在线 / `0` 离线，`0` 同时作为遗嘱 |
| `mc/{id}/cmd` | 平台 → 设备 | 控制指令，字段可选：`led1/led2/led3`、`fan_percent`、`servo_angle`、`buzzer`、`thresholds` |
| `mc/{id}/cmd_ack` | 设备 → 平台 | 回执 `{"id":..., "ok":true|false, "err"?:...}`，`id` 原样带回 |

`thresholds` 对象支持的键：`outdoor`、`hold`、`aqi`、`temperature`、`humidity`、`fan_timeout`、
`light_timeout`、`start`（`HH:MM`）、`end`（`HH:MM`）。下发后立即写入 NVS 并生效。

WebUI 调试：首页「MQTT 上报」卡片可填写 Broker、端口、接入密码与上报间隔（密码留空表示保留已保存值），
并显示连接状态、已发布条数与主题；「立即发布一次」可在未到上报周期时手动推送一条数据。
接口：`GET /api/mqtt`（状态）、`POST /api/mqtt`（保存配置）、`POST /api/mqtt/publish`。

## 与旧固件的兼容性

重构刻意保留了持久化格式，**从 PlatformIO 版本直接烧写本固件，已保存的配置可以直接沿用**：

| 内容 | NVS 命名空间 | 键名 | 格式 |
| --- | --- | --- | --- |
| 阈值 | `envboard` | `thresholds` | `magic(ENV8) + Thresholds + FNV-1a 校验和` |
| Wi-Fi | `wifi_config` | `ssid` / `password` | 字符串 |
| NTP 服务器 | `time_config` | `ntp_server` | 字符串 |
| 蜂鸣器开关 | `buzzer_cfg` | `enabled` | u8 |
| MQTT 配置 | `mqtt_cfg` | `host` / `port` / `pass` / `interval_s` | 字符串 + u32 |

`Thresholds` 结构体在两个版本中逐字段一致（5 个 float + 2 个 uint16 + 2 个 uint32，共 32 字节），
因此 ENV5/6/7/8 的迁移逻辑可以原样复用。已安装过 `Siconn-MontiClass.crt` 的客户端在 IP 不变时
无需重新安装。

## 与 Arduino 版的实现差异

这些差异只影响内部实现，不改变外部行为：

1. **任务模型**：Arduino 版所有逻辑都在 `loop()` 里；ESP-IDF 版 `esp_http_server` 在自己的任务里
   运行回调，因此执行器状态与传感器快照都用互斥锁保护，`sbuf` 等共享数据不再无锁访问。
2. **主循环节奏**：仍为 `vTaskDelay(15ms)`，`CONFIG_FREERTOS_HZ=1000` 保证 1 ms 调度精度。
3. **MQTT 上报**：`components/reporter` 使用 `espressif/mqtt` 组件连接平台内置 Broker，
   上报环境数据与执行器状态、维护 retained 在线状态，并订阅平台指令（执行器与阈值），执行后回执。
   原来的 HTTP Base URL / Token / 负数传输错误码已不再使用。
4. **根证书**：Broker 为明文 TCP，无需证书；`CONFIG_MBEDTLS_CERTIFICATE_BUNDLE` 仍保留供其他 TLS 场景使用。
5. **WebUI 页面**：Arduino 版在响应时用字符串替换拼装导航栏与 RTC 卡片；ESP-IDF 版把拼装结果
   预先落成静态文件（`components/net_portal/web/*.html`），由 CMake 编入固件，输出逐字节一致。
   页面来源与生成脚本见 `tools/compose_webui.py`。
6. **U8g2 字体**：官方 `u8g2_fonts.c` 有 39 MB，这里只保留 `wqy12_t_gb2312` 与 `5x7_tf`，
   由 `tools/trim_u8g2_fonts.py` 精确抽取，编译更快且不改变字形。

## 接口兼容

所有 HTTP 路径、参数与返回字段与 Arduino 版一致，包括：

- `GET /`、`/settings`、`/network`、`/system`；`/auto`、`/thresholds`、`/actuators` 兼容指向系统设置页
- `GET /api/status`、`/api/thresholds`、`/api/lighting-config`、`/api/actuator`、`/api/time`、
  `/api/networks`、`/api/system-info`、`/api/system-log`、`/api/mqtt`
- `POST /api/thresholds`、`/api/lighting-config`、`/api/actuator`、`/api/time`、`/api/wifi`、
  `/api/wifi/reset`、`/api/system-log/clear`、`/api/mqtt`、`/api/mqtt/publish`
- `GET /generate_204`、`/hotspot-detect.html`（302 回首页）

## 验收

板上复测请照着 [ACCEPTANCE.md](ACCEPTANCE.md)：按 P1–P11 顺序执行，涵盖启动日志、
OLED 轮播、传感器、执行器、配网、WebUI、REST 接口、自动策略、NTP、上报、
持久化与稳定性，附串口关键字速查与常见失败排查表。

MQTT 链路可用 mosquitto 客户端联调（用户名必须是设备 ID）：

```bash
# 订阅设备上报
mosquitto_sub -h <平台IP> -p 1883 -u esp32s3-XXXXXXXXXXXX -P <接入密钥> -t 'mc/esp32s3-XXXXXXXXXXXX/#' -v
# 下发一条控制指令（风扇 60%，阈值温度 28 ℃）
mosquitto_pub -h <平台IP> -p 1883 -u esp32s3-XXXXXXXXXXXX -P <接入密钥> \
  -t 'mc/esp32s3-XXXXXXXXXXXX/cmd' -m '{"id":"t1","fan_percent":60,"thresholds":{"temperature":28}}'
```

设备收到后回执到 `mc/{id}/cmd_ack`（`{"id":"t1","ok":true,"ts":"..."}`），并立即发布一条 `actuator` 状态。

## 排障

| 现象 | 排查方式 |
| --- | --- |
| `idf.py` 找不到 | 先在当前终端执行 `export.sh` / `activate_idf_*.sh`，确认 `idf.py --version` 输出 |
| 组件下载失败 | 首次构建需要访问组件仓库；离线环境可把 `managed_components/` 提交到内网镜像 |
| OLED 黑屏 | 串口日志会打印 `[OLED][I2C]` 扫描结果；检查 GPIO17/18、3.3 V 上拉与 0x3C 地址 |
| RTC 提示 `no I2C ACK at 0x51` | 检查 GPIO47/48、供电与上拉。**无 RTC 也能用**：NTP 校准后自动改用系统时间，调度/上报/HTTPS 时间均正常，串口每 10s 重试一次 |
| 串口刷 `i2c.master: probe device timeout` | 早期版本每次读 RTC 都先 probe，设备缺失时每轮卡 20 ms。已改为 1s 缓存 + 10s 退避；正常固件最多每 10s 一行 |
| 灯光自动模式常灭 | 检查 RTC 是否有效、当前是否在 18:00–06:00 时段、室外阈值与无人延时 |
| MQ135 无 AQI | 需预热 180 s，最后 60 s 建立基线；`/api/status` 的 `airReady` 为 false 时属正常 |
| 0x38 有应答但无温湿度 | AHT 还需校准/测量成功才算就绪：看串口 `[AHT10]` 的 `model=` 与 `raw=`；raw 全 `00`/`FF` 时检查 SDA/SCL 与 3.3 V 供电，模块若为 AHT20/21/30 已被自动兼容 |
| 上报出现 `-13` | 目标是 HTTPS 时需要可信时间：先完成 NTP 校时（或 RTC 走时）再上报 |

## 已做的编译验证

在 ESP-IDF v6.0.2 + esp32s3 目标下完成了全量编译，无 error、无 warning：

```text
$ idf.py set-target esp32s3
$ idf.py build
...
monticlass.bin binary size 0x13c3f0 bytes. Smallest app partition is 0x400000 bytes.
0x2c3c10 bytes (69%) free.
Project build complete.
```

| 产物 | 大小 |
| --- | --- |
| `build/monticlass.bin` | 1,295,344 B ≈ 1.24 MiB（分区 4 MiB，剩余 69%） |
| `build/bootloader/bootloader.bin` | 22,496 B |
| `build/partition_table/partition-table.bin` | 3,072 B |

Flash 模式按 IDF 的约定：运行期 QIO + 80 MHz（`CONFIG_ESPTOOLPY_FLASHMODE_QIO=y`），
烧写引导程序时先用 DIO，启动后由 bootloader 自行升级到四线模式；PSRAM 为 80 MHz OPI。

> 硬件相关行为（ADC 曲线、AHT10 时序、PWM 波形、舵机端点）仍需在真实板卡上按根目录
> README 的验收步骤复测；本仓库的 CI 只保证可编译。

