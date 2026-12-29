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

#if OUTDOOR_WEBCAM_LTE
#include "lte_connection.h"
bool syncLteClock(LteConnection &lte, JsonDocument &settings, bool &connected);
#else
bool syncWifiClock();
#endif
void sendStartupNoticeToSlack(time_t bootUtc, bool timeSynced, const StartupPower &power);
// HTTPS送信で既存接続を再利用し、NTP同期の結果を返す。
bool sendPhotoToSlack(const char *path, size_t width, size_t height, bool timeSynced,
                      const CaptureTiming &timing);
void stopNetwork();
