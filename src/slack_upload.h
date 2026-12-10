#pragma once

#include <Arduino.h>
#include <time.h>

struct StartupPower {
  uint16_t batteryMillivolts;
  bool vbusPresent;
};

struct CaptureTiming {
  unsigned long bootMs;
  unsigned long captureMs;
  uint64_t fallbackSleepSeconds;
  time_t consumedTarget;
  time_t firstWakeUtc;
  StartupPower power;
};

// microSD上のWi-Fi設定で接続し、この起動でNTP同期できたかを返す。
bool syncWifiClock();
void sendStartupNoticeToSlack(time_t bootUtc, bool timeSynced, const StartupPower &power);
// HTTPS送信で既存接続を再利用し、NTP同期の結果を返す。
bool sendPhotoToSlack(const char *path, size_t width, size_t height, bool timeSynced,
                      const CaptureTiming &timing);
void stopWifi();
