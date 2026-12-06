#pragma once

#include <Arduino.h>

// JPEGをSlackへ共有し、この起動中にNTPで同期できたかを返す。
#if OUTDOOR_WEBCAM_LTE
#include "lte_connection.h"
bool sendPhotoToSlack(const char *path, size_t width, size_t height, XPowersPMU &pmu);
#else
bool sendPhotoToSlack(const char *path, size_t width, size_t height);
#endif
