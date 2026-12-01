#pragma once

#include <Arduino.h>

// マウント済みのmicroSDからJPEGを読み出してSlackへ共有する。
void sendPhotoToSlack(const char *path, size_t width, size_t height);
