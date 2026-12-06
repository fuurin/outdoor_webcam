#pragma once

#if OUTDOOR_WEBCAM_LTE
#include <ArduinoJson.h>
#include <esp_modem_c_api_types.h>
#include <esp_netif.h>

#define XPOWERS_CHIP_AXP2101
#include <XPowersLib.h>

class LteConnection {
public:
  explicit LteConnection(XPowersPMU &pmu) : pmu_(pmu) {}
  ~LteConnection();
  LteConnection(const LteConnection &) = delete;
  LteConnection &operator=(const LteConnection &) = delete;
  bool begin(const JsonDocument &settings);

private:
  bool command(const char *command, const char *expected = nullptr, int timeoutMs = 1000);
  XPowersPMU &pmu_;
  esp_netif_t *netif_ = nullptr;
  esp_modem_dce_t *modem_ = nullptr;
  bool powered_ = false;
  bool dataMode_ = false;
};
#endif
