#pragma once

#include <Arduino.h>

// JPEGをSlackへ共有し、この起動中にNTPで同期できたかを返す。
bool sendPhotoToSlack(const char *path, size_t width, size_t height);
