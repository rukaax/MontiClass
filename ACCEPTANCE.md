# MontiClass（ESP-IDF 版）验收清单

用于在真实板卡上复测 ESP-IDF 重构版本。按顺序执行 P1–P10，每项全部打勾即判定通过；
任一项不符合时记录到文末"验收结论"，并附串口日志片段。

- 适用固件：v2.1+（仓库根目录 `./build.sh`，产物 `build/monticlass.bin`）
- 硬件接线：与根目录 README「硬件与接线」完全一致，**不需要改动任何接法**
- 预计耗时：约 60–90 分钟（含 MQ135 预热 3 分钟、稳定性观察 30 分钟）
- 判定依据：串口日志（115200）+ OLED + WebUI + HTTP 接口返回

| 记录项 | 填写 |
| --- | --- |
| 测试日期 / 测试人 | |
| 板卡型号 / Flash / PSRAM | |
| 芯片 MAC（`/api/system-info` 的 `cpuId`） | |
| 固件版本（`idf.py build` 输出的 git 版本或构建时间） | |
| 路由器 SSID / 网段 | |

---

## 0. 测试准备

### 0.1 接线复核（上电前）

| 模块 | 信号 | GPIO | 复核要点 | ☐ |
| --- | --- | --- | --- | --- |
| SSD1306 OLED | SDA / SCL | 17 / 18 | 3.3 V 供电、SDA/SCL 上拉到 3.3 V、地址 0x3C | ☐ |
| PCF8563T RTC | SDA / SCL | 47 / 48 | **独立 I²C 总线**，不能与 OLED 并联 | ☐ |
| ~~EC11~~ | — | — | **已移除**：不再需要旋钮，GPIO4/5/8 空出 | ☐ |
| 蜂鸣器（低电平触发） | SIG | 9 | 模块 VCC 按规格，勿直驱裸蜂鸣器 | ☐ |
| TEMT6000 1（室内） | AO | 7 | 3.3 V 供电；越亮电压越高 | ☐ |
| TEMT6000 2（室外） | AO | 6 | 3.3 V 供电；越亮电压越高 | ☐ |
| MQ135 | AO | 15 | **必须经 10 kΩ/18 kΩ 分压**，禁止直连 5 V 输出 | ☐ |
| AHT10 | SDA / SCL | 17 / 18 | 与 OLED **共用 I2C0**，地址 0x38；VCC 3.3 V，总线需上拉 | ☐ |
| LD2402 | OUT | 10 | OUT 高电平不得超过 3.3 V | ☐ |
| SG90 舵机 | PWM | 21 | **独立 5 V 电源**，与 ESP32 共地 | ☐ |
| AVC 4 线风扇 | PWM / TACH | 42 / 41 | 风扇用 12 V 独立电源并与 ESP32 共地；TACH 需上拉 | ☐ |
| LED 1/2/3 | Gate | 11 / 12 / 13 | CJ3400 低侧，栅极 100 Ω + 10 kΩ 下拉，LED 串限流 | ☐ |

> 所有模块必须与 ESP32 **共地**；任何 GPIO 输入不得超过 3.3 V。

### 0.2 工具

- 串口终端：`idf.py -p /dev/ttyUSB0 monitor`（115200）
- 手机或电脑：可连接 2.4 GHz Wi-Fi，能访问设备 IP
- `curl`（接口验收）
- mosquitto 客户端（`mosquitto_sub` / `mosquitto_pub`）用于观察上报与下发指令
- 手电筒 / 遮挡物（TEMT6000）、热风或空调（温度）、人体走动（雷达）

### 0.3 参考默认值（无已保存配置时）

| 参数 | 默认值 |
| --- | --- |
| 室外开灯阈值（光敏 2） | 50% |
| 室内目标光照（光敏 1） | 50% |
| 相对 AQI 上限 / 温度上限 / 湿度上限 | 100 / 30.0 °C / 60% |
| 自动调光时段 | 18:00–06:00（跨午夜；起止相同=全天） |
| 无人关风扇 / 关灯延时 | 60 s / 60 s |
| NTP 服务器 | `pool.ntp.org`（固定 Asia/Shanghai） |
| 蜂鸣器 | 启用 |
| MQTT 上报间隔 | 10 s |

---

## P1 烧录与启动

```bash
./build.sh -p /dev/ttyUSB0 flash monitor     # 自动加载 IDF 环境；也可用已激活环境下的 idf.py
```

建议首次验收先擦除（会清空阈值/Wi-Fi 等已保存配置，属正常）：

```bash
idf.py -p /dev/ttyUSB0 erase-flash
idf.py -p /dev/ttyUSB0 flash monitor
```

**期望串口日志**（IDF 会在前面加 `I (毫秒) 标签:` 前缀；`[xxx]` 为业务日志内容）：

| 顺序 | 关键字 | 含义 | ☐ |
| --- | --- | --- | --- |
| 1 | `[boot] Classroom ESP32 monitor (ESP-IDF)` | 固件启动 | ☐ |
| 2 | `[MEM] flash=16MB psram=yes psram_size=8MB` | Flash/PSRAM 识别正确 | ☐ |
| 3 | `[BUZZER] initialized gpio=9 ... enabled=1` | 蜂鸣器尽早静音完成 | ☐ |
| 4 | `[NVS] no valid saved thresholds; using defaults` | 首次上电使用默认阈值 | ☐ |
| 5 | `[OLED][I2C] ACK address=0x3C` 与 `target 0x3C responded` | OLED 在线 | ☐ |
| 6 | `[RTC] PCF8563T I2C ready SDA=47 SCL=48: YYYY-MM-DD hh:mm:ss` | RTC 在线且时间有效 | ☐ |
| 7 | `[SERVO] initialized gpio=21 ... reversed=yes` | 舵机 PWM 就绪 | ☐ |
| 8 | `[FAN] initialized L9110H IN1=GPIO41 IN2=GPIO42 pwm=20000Hz` | 风扇 PWM 就绪 | ☐ |
| 9 | `[LIGHT] initialized ... maxDuty=1023/1023 (100% = full 5V)` | 三路 LED 就绪（5V 灯带，无电压限幅） | ☐ |
| 10 | `[MQTT] device_id=esp32s3-XXXXXXXXXXXX configured=no report=10s heartbeat=60s` | 上报模块初始化 | ☐ |
| 11 | `[WiFi] provisioning AP: RX-Classroom-demo (open), portal: http://192.168.4.1` | 进入配网 | ☐ |
| 12 | `ADC: initialized light1=GPIO7 light2=GPIO6 mq135=GPIO15` | ADC 就绪 | ☐ |
| 13 | `[AHT10] initialized addr=0x38 model=AHT10 ...: 24.5C 55.2%` | AHT10 就绪且首次读数正常（model 可能是 AHT20/21/30） | ☐ |
| 14 | `[sensor] MQ135 warming up for 180s` | 开始预热计时 | ☐ |

**判定**：无 `ERROR`、无 `abort()`、无重启循环；OLED 显示"教室环境监测"开机画面后进入监测页。

> 说明：若 RTC 显示 `no I2C ACK at 0x51`，先修接线再继续；RTC 无效时自动照明会一直关闭，P6 无法验收。

---

## P2 硬件自检（可离线，不必配网）

### P2.1 OLED 轮播页

| 步骤 | 操作 | 期望 | ☐ |
| --- | --- | --- | --- |
| 1 | 上电后观察 10 秒 | 画面顶部为反白标题条，中间一个超大数字，底部一排页码方块 | ☐ |
| 2 | 等待自动翻页 | 每 3 秒切换一页，顺序：温度 → 湿度 → 室内光照 → 室外光照 → 空气质量 → 气压 | ☐ |
| 3 | 检查标题与单位 | 各页标题与单位匹配（温度 °C / 湿度 % / 光照 % / 空气质量 AQI / 大气压 hPa） | ☐ |
| 4 | 制造一次温度或湿度超限 | 对应页标题条右侧出现实心黑块（告警标记），数值仍清晰 | ☐ |
| 5 | 章节 2.4 拔掉 OLED 后上电 | 串口提示并两声短鸣；恢复后轮播重新出现 | ☐ |
| 6 | 中文显示 | 标题与单位无乱码、无截断 | ☐ |

### P2.2 传感器

| 步骤 | 操作 | 期望 | ☐ |
| --- | --- | --- | --- |
| 1 | 用手遮住光敏 1 | "光1"百分比下降（TEMT6000 越暗输出越低，未做反向换算） | ☐ |
| 2 | 手电筒照光敏 2 | "光2"百分比上升，接近 100% | ☐ |
| 3 | 上电前 3 分钟 | "空气:预热 NNNN" 显示原始 ADC，无 AQI | ☐ |
| 4 | 预热满 180 s | 变为"空气AQI: 50"左右，串口 `[sensor] MQ135 warmup complete; baseline ADC=...` | ☐ |
| 5 | 对 MQ135 呼气/靠近酒精棉 | AQI 上升，WebUI `/api/status` 的 `airRaw`/`airMv` 同步变化 | ☐ |
| 6 | 查看温湿度 | 数值合理（±0.3 °C / ±2 %RH），2 s 左右刷新一次 | ☐ |
| 7 | 拔掉 AHT10 的 SDA（或断电） | 显示"温度: --.-C"、湿度"--%"，且风扇/舵机不被旧值驱动 | ☐ |
| 8 | 恢复 AHT10 接线 | 数值恢复，串口无持续报警 | ☐ |
| 9 | 手在 LD2402 前移动 | WebUI 首页"人体存在"变为"有人"（OLED 监测页不显示该项） | ☐ |

### P2.3 执行器（走 WebUI「执行器调试」页最方便）

先打开 `http://<设备IP>/actuators`（未配网时可用 192.168.4.1）。

| 步骤 | 操作 | 期望 | ☐ |
| --- | --- | --- | --- |
| 1 | 舵机点 0°/90°/180° | 转到对应位置；**180° 为逻辑开**；串口 `[SERVO] manual target=...` | ☐ |
| 2 | 拖动半圆表盘 | 指针与角度联动，右端 0°、向左递增 | ☐ |
| 3 | 风扇"启动" + 速度 50% | 出风；显示"50% · 手动 · NNNN RPM"，转速随占空比变化 | ☐ |
| 4 | 把速度从 50% 调到 100% | RPM 明显上升；100% 时接近风扇额定转速（DBTA0420B2U 约 8000+ RPM） | ☐ |
| 5 | 风扇"停止" | 停转，RPM 在 0.5 s 内落到 0（有惯性时会短暂显示余转） | ☐ |
| 6 | 自动模式下目标转速从 0 上升 | 先直接到 40% 再逐步细分，不会低速堵转（手动模式允许 1% 起步） | ☐ |
| 7 | LED 1/2/3 分别设 0/50/100% | 三路独立且亮度递增；100% 即满占空比（5 V 全亮） | ☐ |
| 8 | 万用表测 LED 支路 | 100% 时占空比拉满，平均电压≈5 V；50% 时约为一半 | ☐ |
| 9 | 关掉蜂鸣器开关 | 串口 `[BUZZER] enabled=0 saved to NVS`，随后越限不响 | ☐ |
| 10 | 重新启用 | `enabled=1` | ☐ |
| 11 | 三路都点"恢复自动" | 显示"自动"，灯光/风扇交回策略控制 | ☐ |

### P2.4 蜂鸣器与 I²C 掉线告警

| 步骤 | 操作 | 期望 | ☐ |
| --- | --- | --- | --- |
| 1 | 启用蜂鸣器，制造一次温度超限（阈值临时调到 20 °C） | 响约 0.5 s **一次**；串口 `[BUZZER] threshold crossed: new=0x08` + `one-shot beep completed` | ☐ |
| 2 | 持续保持超限 | 不再重复鸣叫 | ☐ |
| 3 | 断电后拔掉 OLED 排线再上电 | 串口 `[OLED] disabled: I2C target unavailable`，并听到**两声短鸣**；设备其余功能正常 | ☐ |
| 4 | 恢复排线 | 重新上电后 OLED 正常 | ☐ |

---

## P3 配网验收

| 步骤 | 操作 | 期望 | ☐ |
| --- | --- | --- | --- |
| 1 | 首次上电（或"清除已保存网络"后） | 出现无密码热点 **RX-Classroom-demo**；OLED 左侧二维码 + 右侧 SSID/无密码提示 | ☐ |
| 2 | 手机连该热点 | 访问 <http://192.168.4.1/> 自动跳出 WebUI（或扫码进入） | ☐ |
| 3 | 访问任意不存在路径，如 `/foo` | 302 跳回 `/`（Captive Portal 生效） | ☐ |
| 4 | 访问 `/generate_204` | 302 到 `/` | ☐ |
| 5 | 网络页"扫描附近热点" | 列出 2.4 GHz SSID（同名去重），状态显示"找到 N 个热点" | ☐ |
| 6 | 选择路由器并提交密码 | 页面提示"已保存，设备正在连接"；OLED 切到"正在连接 WiFi" | ☐ |
| 7 | 连接成功 | 串口 `[WiFi] connected: http://192.168.x.y`；OLED 自动回监测页 | ☐ |
| 8 | 用同网段电脑访问 `http://192.168.x.y/` | WebUI 首页正常 | ☐ |
| 9 | 故意输错密码 | 约 15 s 后串口 `connection timed out; reopening provisioning AP`，热点重新出现 | ☐ |
| 10 | 选择隐藏网络 → 手动输入 SSID | 可正常连接 | ☐ |
| 11 | 点"清除已保存网络" | 提示已清除，热点重新开启；**阈值不受影响** | ☐ |
| 12 | 配网提示页 1 分钟后 | OLED 回监测页，但热点与 WebUI 仍可用 | ☐ |

---

## P4 WebUI 页面验收

| 页面 | 检查点 | 期望 | ☐ |
| --- | --- | --- | --- |
| `/` 首页 | 实时数据 | 光照/空气/温度/湿度每 2 s 刷新；预热期显示"预热并建立基线中" | ☐ |
| | 顶部网络行 | 配网时显示"配网热点：RX-Classroom-demo（无密码）"，联网后显示设备 IP | ☐ |
| | 上报摘要 | "最近发布/发布条数/MQTT 连接"随时间更新 | ☐ |
| | RTC 卡片 | 显示上海时间，可保存 NTP、手动校时、立即 NTP 校时 | ☐ |
| `/thresholds` | 拖动 7 个滑块 + 起止时间 | 保存后立即生效；越界（如温度 61）被拒绝并提示 | ☐ |
| `/network` | 扫描/连接/清除 | 与 P3 一致 | ☐ |
| `/actuators` | 四张卡片 | 与 P2.3 一致；状态每 1 s 刷新，手动操作后不跳变 | ☐ |
| `/system` | 芯片/频率/CPU ID | 显示 `esp32s3`、240 MHz、12 位 MAC | ☐ |
| | Flash/程序占用 | Flash=16 MB；程序占用约 1.2 MB / 分区 4 MB | ☐ |
| | 堆 / PSRAM | 堆与 PSRAM 总量、剩余合理（PSRAM 应"已检测"） | ☐ |
| | I²C 实时设备 | OLED 总线含 `0x3C (SSD1306 OLED)`，RTC 总线含 `0x51 (PCF8563T RTC)` | ☐ |
| | 系统日志 | 列出启动日志；"清空日志"后为空；刷新后仍为空 | ☐ |
| 手机布局 | 窄屏 | 卡片单列、按钮可点、无横向滚动 | ☐ |

---

## P5 REST 接口验收

把 `IP` 换成设备地址，逐条执行；返回 JSON 字段应与下表一致（只列关键字段）。

```bash
IP=192.168.1.88

curl -s http://$IP/api/status
curl -s http://$IP/api/thresholds
curl -s http://$IP/api/lighting-config
curl -s http://$IP/api/actuator
curl -s http://$IP/api/time
curl -s "http://$IP/api/networks?start=1"
curl -s http://$IP/api/system-info
curl -s http://$IP/api/system-log
curl -s http://$IP/api/reporting
curl -s http://$IP/api/reporting/logs
```

| 接口 | 关键字段 | ☐ |
| --- | --- | --- |
| `/api/status` | `light/light2/air/airRaw/airMv/airBaseline/airReady/temperature/humidity/presence/provisioning/connected/rtcNow/rtcValid/ntpServer/apSsid/ip` | ☐ |
| `/api/thresholds` | `outdoor/hold/aqi/temperature/humidity/fanTimeout/lightingTimeout/start/end` | ☐ |
| `/api/lighting-config` | 追加 `light1/light2/threshold/hold/automatic/rtcValid/scheduleActive/outdoorDark/presenceRecent` | ☐ |
| `/api/actuator` | `ready/angle/manual/fanReady/fanRunning/fanManual/fanDirection/fanSpeed/lightingReady/lightingManual/led1..3Brightness/buzzerEnabled` | ☐ |
| `/api/time` | `now/date/time/valid/ntpServer/ntpPending` | ☐ |
| `/api/networks` | `networks[]/scanning/error`（轮询到 `scanning:false` 后出结果） | ☐ |
| `/api/system-info` | `chip/cpuMHz/cpuId/flashBytes/appBytes/appPartitionBytes/heap*/psram*/temperature(null)/oledI2c/rtcI2c` | ☐ |
| `/api/mqtt` | `deviceId/broker/port/reportIntervalSec/configured/online/linkUp/passwordConfigured/hasPublish/lastPublishMs/publishCount/topicReport/topicCmd/topicAck/uptimeMs` | ☐ |
| `/api/reporting/logs` | 数组，元素含 `timeMs/kind/code/requestBytes/response` | ☐ |

写接口（逐条执行，注意返回码）：

```bash
# 保存阈值（应 200 + ok:true）；把 temperature 改成 20 便于触发告警
curl -s -X POST http://$IP/api/thresholds \
  -d 'outdoor=50&hold=50&aqi=100&temperature=20&humidity=60&fan_timeout=60&lighting_timeout=60&start=18%3A00&end=06%3A00'
# 越界应 400
curl -s -o /dev/null -w '%{http_code}\n' -X POST http://$IP/api/thresholds \
  -d 'outdoor=50&hold=50&aqi=100&temperature=61&humidity=60&fan_timeout=60&lighting_timeout=60&start=18%3A00&end=06%3A00'
# 手动控制舵机 / 风扇 / LED / 蜂鸣器
curl -s -X POST http://$IP/api/actuator -d 'servo_angle=90'
curl -s -X POST http://$IP/api/actuator -d 'fan_direction=1&fan_speed=50'
curl -s -X POST http://$IP/api/actuator -d 'led1_brightness=20&led2_brightness=60&led3_brightness=100'
curl -s -X POST http://$IP/api/actuator -d 'buzzer_enabled=0'
# 非法参数应 400；PWM 未就绪应 503（正常硬件不会出现）
curl -s -o /dev/null -w '%{http_code}\n' -X POST http://$IP/api/actuator -d 'servo_angle=200'
# 恢复自动
curl -s -X POST http://$IP/api/actuator -d 'mode=auto'
```

| 检查点 | 期望 | ☐ |
| --- | --- | --- |
| 保存阈值返回 | `{"ok":true,"message":"全部阈值已保存"}` | ☐ |
| 越界阈值 | HTTP 400 + `阈值超出允许范围` | ☐ |
| 非法舵机角度 | HTTP 400 + 角度范围提示 | ☐ |
| `mode=auto` | `已恢复自动控制`，执行器回到自动 | ☐ |

---

## P6 自动控制策略验收

> 所有测试前先点"恢复自动"，并在 `/thresholds` 页把参数调成易触发值。
> 判定时同步看串口：`[LIGHT] automatic ...`、`[FAN] automatic target ...`、`[SERVO] automatic target=...`。

### P6.1 自动照明（三路同步）

| 场景 | 设置 | 期望 | ☐ |
| --- | --- | --- | --- |
| 时段外 | 时段设为当前时间之外（如现在 12:00，设 18:00–06:00） | 三路 LED 关闭，且新光照样本不会点亮 | ☐ |
| 时段内 + 室外不够暗 | 时段覆盖当前；室外阈值调到 5%（室外光照 50% 时不满足） | 保持关闭 | ☐ |
| 时段内 + 室外够暗 | 室外阈值调到 90%；室内目标 50% | LED 逐步点亮，串口 `dir=1 synchronizedDuty=...` | ☐ |
| 室内已达标 | 用手电筒照光敏 1 使读数 > 52% | `dir=-1` 逐步变暗 | ☐ |
| 死区 | 室内读数在目标 ±2% 内 | `dir=0`，占空比保持不变 | ☐ |
| 增量速率 | 观察串口 2 s 一条的 `synchronizedDuty` | 每次只增加/减少约 1%（10/1023） | ☐ |
| 无人延时 | 遮住雷达让"无人"持续超过 60 s | 灯自动关闭（独立于风扇延时） | ☐ |
| 迟滞 | 室外读数在阈值附近抖动 | 不会频繁开关（退出阈值 +1%） | ☐ |

### P6.2 自动风扇

| 场景 | 设置 | 期望 | ☐ |
| --- | --- | --- | --- |
| 无告警 | 三项阈值调高 | 停转 | ☐ |
| 单项超限 | 温度阈值调到 20 °C，用手捂 AHT10 | 启动并直接到 **40%**，随后每 100 ms 最多 +1%，RPM 同步上升 | ☐ |
| 接近目标 | 观察 `[FAN] automatic target ... current=...` | 距目标 ≤2% 时保持 | ☐ |
| 超限加深 | 继续升温 | 目标转速上升（AQI/温度/湿度按 100%/6 °C/20% 归一化，取主负荷+其余 50%） | ☐ |
| 恢复 | 温度回到阈值下 | 逐步降到 40% 后停止 | ☐ |
| 无人延时 | 无人超过 60 s（与灯光延时独立可设不同值） | 风扇停止 | ☐ |
| 手动优先 | 手动设 30% 后保持 1 分钟 | 自动策略不覆盖 | ☐ |

### P6.3 通风舵机

| 场景 | 设置 | 期望 | ☐ |
| --- | --- | --- | --- |
| 0–1 项告警 | 仅温度超限 | 保持 0°（关） | ☐ |
| ≥2 项告警 | 温度 + 湿度同时超限 | 转到 180°（开），串口 `[SERVO] automatic target=180 deg` | ☐ |
| 回落到 1 项 | 湿度恢复 | 回 0° | ☐ |
| 光照/人体不参与 | 只改变光照或人体 | 舵机不动 | ☐ |

### P6.4 告警蜂鸣

| 场景 | 期望 | ☐ |
| --- | --- | --- |
| 温度由正常变为超限 | 响一次约 0.5 s | ☐ |
| 持续超限 | 不再响 | ☐ |
| 恢复后再超限 | 再响一次 | ☐ |
| AQI/湿度同理 | 各自触发一次 | ☐ |
| 关闭蜂鸣器后越限 | 不响 | ☐ |

---

## P7 时钟与 NTP

| 步骤 | 操作 | 期望 | ☐ |
| --- | --- | --- | --- |
| 1 | 首页 RTC 卡片看当前时间 | 与手机时间一致（上海时区） | ☐ |
| 2 | 手动改时间（例如 +2 分钟）→ 保存 | 提示"手动校时完成"，读数立即变化 | ☐ |
| 3 | 点"立即 NTP 校时" | 提示已发送；串口 `[RTC] NTP sync started` → `[RTC] NTP synchronized: ...` | ☐ |
| 4 | 断电 1 分钟后重新上电 | RTC 继续走时（不回到 2000 年） | ☐ |
| 4b | 不接 RTC 上电（可选项） | 串口提示 10s 重试；NTP 成功后 `rtcNow` 仍有效，自动调光时段照常生效 | ☐ |
| 5 | 校验格式 | `rtcNow` 形如 `2026-12-06T23:58:00+08:00` | ☐ |
| 6 | 断网状态下点 NTP | 返回 409 + "Wi-Fi 联网后自动校时" | ☐ |
| 7 | 改 NTP 服务器为非法值（含空格/中文） | 返回 400 "NTP 服务器格式或保存失败" | ☐ |

---

## P8 MQTT 上报与指令下发

### P8.1 连接与上报

准备：电脑上用 mosquitto 客户端订阅（用户名必须是设备 ID）：

```bash
mosquitto_sub -h <BrokerIP> -p 1883 -u esp32s3-XXXXXXXXXXXX -P <接入密钥> -t 'mc/esp32s3-XXXXXXXXXXXX/#' -v
```

设备 WebUI 首页「MQTT 上报」填 Broker 地址、端口 1883、接入密码、上报间隔 10 s，保存。

| 步骤 | 期望 | ☐ |
| --- | --- | --- |
| 1 | 保存后 5 s 内 | 串口 `[MQTT] connected <broker>:1883 as esp32s3-...`；WebUI 显示"已连接" | ☐ |
| 2 | 订阅端 | 收到 `mc/{id}/online` = `1`（retained） | ☐ |
| 3 | 每 10 s | 收到 `mc/{id}/report`，含 `device_id/light1/light2/light1_adc/light2_adc/presence`；MQ135 预热后含 `aqi`；温湿度有效时含 `temperature/humidity`；接入 BMP280 时含 `pressure`；RTC/NTP 有效时含 `ts` | ☐ |
| 4 | 修改灯带亮度 | 收到 `mc/{id}/actuator`，`led1..3` 与设置一致；状态不变时不重复发布 | ☐ |
| 5 | 点"立即发布一次" | 立即收到一条 `report` 与一条 `actuator` | ☐ |
| 6 | 设备断电 | 订阅端收到 `online` = `0`（遗嘱生效），平台显示离线 | ☐ |
| 7 | 密码留空再次保存 | `passwordConfigured` 仍为 true（保留原密钥） | ☐ |

### P8.2 指令下发

向 `mc/{id}/cmd` 发布下列 JSON，逐条验证：

| 步骤 | 发送内容 | 期望 | ☐ |
| --- | --- | --- | --- |
| 1 | `{"id":"c1","fan_percent":60}` | 风扇转到 60%；`cmd_ack` `{"id":"c1","ok":true}`；收到 `actuator`，`fan_percent=60`、`manual=true` | ☐ |
| 2 | `{"id":"c2","led1":30,"led2":40,"led3":50}` | 三路灯对应亮度，`cmd_ack` ok | ☐ |
| 3 | `{"id":"c3","servo_angle":120}` | 舵机到 120°，`cmd_ack` ok | ☐ |
| 4 | `{"id":"c4","buzzer":false}` | 蜂鸣器关闭并持久化，`cmd_ack` ok | ☐ |
| 5 | `{"id":"c5","thresholds":{"temperature":28,"humidity":55}}` | `/api/thresholds` 显示 28 / 55；重启后仍生效；`cmd_ack` ok | ☐ |
| 6 | `{"id":"c6","thresholds":{"start":"19:00","fan_timeout":30}}` | 自动调光开始时间 19:00、无人关风扇 30 s | ☐ |
| 7 | `{"id":"c7","fan_percent":150}` | 钳位到 100%，`cmd_ack` ok | ☐ |
| 8 | 非法 JSON（如 `{`） | 设备串口 `cmd: invalid JSON, ignored`，不回执 | ☐ |
| 9 | 用其他用户名订阅同一主题 | 收不到任何数据（Broker ACL 隔离） | ☐ |

### P8.3 失败注入

| 场景 | 期望 | ☐ |
| --- | --- | --- |
| Broker 地址不存在 | 串口无 `connected`；WebUI 显示"连接中"，每 5 s 自动重连 | ☐ |
| 密码错误 | Broker 拒绝连接，反复重连，不产生上报 | ☐ |
| Wi-Fi 断开 | 串口 `[MQTT] disconnected`，订阅端收到 `online` = `0` | ☐ |
| 上报间隔填 0 或超过 3600 | 保存时被拒绝或钳位到合法范围 | ☐ |

---

## P9 持久化与旧固件兼容

| 步骤 | 操作 | 期望 | ☐ |
| --- | --- | --- | --- |
| 1 | 修改若干阈值 + 上报配置 + 关蜂鸣器 | 正常保存 | ☐ |
| 2 | 断电重上电（**不擦除**） | 串口 `[NVS] thresholds restored: ...`，数值与断电前一致；MQTT 配置与蜂鸣器状态保留 | ☐ |
| 3 | "清除已保存网络"后重启 | Wi-Fi 被清除，**阈值/上报/蜂鸣器仍保留** | ☐ |
| 4 | 从 PlatformIO 版升级（可选但推荐）：先烧 Arduino 版，把室外阈值改成 55%，再执行 `idf.py flash`（**不 erase**） | 串口 `[NVS] thresholds restored: outdoorLight=55%`，Wi-Fi 沿用（MQTT 配置需在 WebUI 重新填写） | ☐ |
| 5 | 回退到 Arduino 版（可选） | `pio run -t upload` 会一并写入它自己的分区表与 otadata，可正常启动；只要不 `erase`，NVS 仍保留 | ☐ |
| 6 | 恢复出厂 | `idf.py erase-flash` 后重新烧录，回到默认阈值与配网热点 | ☐ |

> 兼容性来自相同的 NVS 命名空间/键名与 `Thresholds` 二进制格式（ENV8，32 字节）。
> 分区表的 `nvs` 起始偏移都是 `0x9000`，因此数据可跨版本读取。

---

## P10 稳定性与异常

| 步骤 | 操作 | 期望 | ☐ |
| --- | --- | --- | --- |
| 1 | 连续运行 30 分钟（联网 + 上报 5 s 周期） | 无重启；`/api/reporting` 的 `uptimeMs` 单调增长 | ☐ |
| 2 | 期间每 5 分钟看一次 `/api/system-info` | `heapFree` 不持续下降（波动 < 8 KB 视为正常） | ☐ |
| 3 | 期间 WebUI 首页连续刷新 | 无空白/报错，数值持续更新 | ☐ |
| 4 | 拔掉 Wi-Fi 路由器（模拟断网） | 设备不自动反复重连（与本项目原有行为一致）；恢复后重启即可重新连上 | ☐ |
| 5 | 拔掉 RTC 排线 | 串口提示无 ACK；灯光自动模式保持关闭；其余功能正常 | ☐ |
| 6 | 拔掉 TEMT6000 1 的 AO | 读数接近 0 的极端值，不崩溃；手动模式仍可控 | ☐ |
| 7 | 高频刷新 WebUI 同时观察 OLED | 无死机，轮播与接口仍响应 | ☐ |

---

## 附录 A 串口关键字速查

| 关键字 | 模块 | 说明 |
| --- | --- | --- |
| `[boot]` `[MEM]` | main | 启动横幅与 Flash/PSRAM |
| `[NVS] thresholds restored/saved` | app_core | 阈值读写与迁移 |
| `[NVS] migrating ENV5/6/7` | app_core | 旧格式迁移（一次性） |
| `[OLED][I2C]` | ui | 总线扫描、地址应答、失败原因 |
| `[RTC]` | timekeeper | RTC 读数、NTP 开始/完成/超时 |
| `[SERVO]` `[FAN]` `[LIGHT]` | actuators | 初始化、自动/手动目标、风扇 RPM |
| `[BUZZER]` | actuators | 越限鸣叫、开关持久化 |
| `[sensor]` `ADC:` `AHT10:` | sensors | 预热、基线、驱动就绪 |
| `[MQTT]` | reporter | 上报结果与传输错误码 |
| `[WiFi]` | net_portal | 配网、连接、扫描、超时 |

## 附录 B 常见失败与排查

| 现象 | 可能原因 | 处理 |
| --- | --- | --- |
| 上电无任何日志 | 供电不足 / USB 线仅充电 | 换数据线，测 5 V 与 3.3 V |
| `no I2C ACK at 0x51` | RTC 未供电、SDA/SCL 接反、缺上拉 | 核对 GPIO47/48 与 3.3 V 上拉 |
| `[OLED] disabled` + 两声短鸣 | 0x3C 无应答 | 核对 GPIO17/18、地址、上拉 |
| LED 三路都不亮 | 自动时段外 / 室外阈值不满足 / 无人超时 | 先用手动 100% 验证线路，再查 P6.1 |
| 灯光常亮不灭 | 手动模式未退出 | `/api/actuator` 看 `lightingManual`，点"恢复自动" |
| 风扇不转 | 12 V 电源未接、PWM 未接或共地缺失 | 手动 100% 测试；`[FAN]` 日志看 PWM 写入是否成功 |
| RPM 恒为 0 | TACH 未接/未上拉，或脉冲数配置不符 | 检查 GPIO41 上拉；必要时改 `FAN_TACH_PULSES_PER_REV` |
| 舵机抖动或不动 | 舵机由 3.3 V 供电、共地缺失 | 换独立 5 V 电源并共地 |
| AQI 一直为空 | 未满 180 s 预热 | 等预热完成，看 `airReady` |
| 上报 `-13` | RTC/NTP 时间未就绪 | 先完成 P7，再测 HTTPS |
| MQTT 一直“连接中” | Broker 不可达 / 密码错误 | `telnet <broker> 1883`；核对密码与端口；串口看是否反复重连 |

---

## 验收结论

| 项 | 内容 | 结果 | 备注 / 日志片段 |
| --- | --- | --- | --- |
| P1 | 烧录与启动 | ☐ 通过 ☐ 不通过 | |
| P2 | 硬件自检 | ☐ 通过 ☐ 不通过 | |
| P3 | 配网 | ☐ 通过 ☐ 不通过 | |
| P4 | WebUI 页面 | ☐ 通过 ☐ 不通过 | |
| P5 | REST 接口 | ☐ 通过 ☐ 不通过 | |
| P6 | 自动控制策略 | ☐ 通过 ☐ 不通过 | |
| P7 | 时钟与 NTP | ☐ 通过 ☐ 不通过 | |
| P8 | MQTT 上报与指令下发 | ☐ 通过 ☐ 不通过 | |
| P9 | 持久化与兼容 | ☐ 通过 ☐ 不通过 | |
| P10 | 稳定性与异常 | ☐ 通过 ☐ 不通过 | |

总体结论：☐ 通过 ☐ 有条件通过（列出遗留项）☐ 不通过

遗留问题：

1.
2.
3.
