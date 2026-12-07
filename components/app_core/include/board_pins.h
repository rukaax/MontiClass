/**
 * @file board_pins.h
 * @brief 全部 GPIO 的唯一来源。
 *
 * 与 Arduino 版 include 目录中的 Pins 定义、README 接线表保持一致。
 * ESP-IDF 版用 C 编写，因此这里以宏的形式提供同样的名字（原 kXxx，
 * 现在直接使用 kXxx）。
 */
#pragma once

// --- SSD1306 OLED（I2C 总线 0）---
#define kOledSda 17
#define kOledScl 18
#define kOledAddress 0x3C  // 7 位地址

// --- PCF8563T RTC（I2C 总线 1，独立于 OLED）---
#define kRtcSda 47
#define kRtcScl 48
#define kRtcAddress 0x51  // 7 位地址

// --- EC11 旋转编码器：已移除，GPIO4/5/8 空出（保留注释便于回头接线）---

// --- 低电平触发无源蜂鸣器 ---
#define kBuzzer 9

// --- 光敏与气体传感器（AO 不得超过 3.3V）---
#define kLight1 7   // 室内
#define kLight2 6   // 室外
#define kMq135 15   // 经 10k/18k 分压
#define kAht10Address 0x38  // AHT10 温湿度：与 OLED 共用 I2C0（GPIO17/18），不再占用 GPIO16
#define kLd2402 10  // 高电平表示有人

// --- 执行器 ---
#define kServo 21   // SG90 PWM
// AVC DBTA0420B2U 4 线风扇：PWM 调速 + TACH 转速反馈（不再使用 L9110H）
#define kFanPwm 42   // 风扇 PWM 输入（25 kHz，占空比 0..100%）
#define kFanTach 41  // 风扇转速反馈（开漏，内部上拉，下降沿计数）
#define kLed1 11    // CJ3400 低侧 NMOS
#define kLed2 12
#define kLed3 13
