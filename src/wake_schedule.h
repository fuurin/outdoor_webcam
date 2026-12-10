#pragma once

#include <time.h>

constexpr time_t kSecondsPerDay = 24 * 60 * 60;
constexpr time_t kJstOffset = 9 * 60 * 60;
constexpr time_t kNoonUtc = 3 * 60 * 60;

constexpr bool isNoonMinuteJst(time_t utc) {
  return utc % kSecondsPerDay >= kNoonUtc && utc % kSecondsPerDay < kNoonUtc + 60;
}

// 12:00 JST = 03:00 UTC。当日分を撮影した場合は翌日以降を選ぶ。
inline time_t nextNoonJst(time_t now, time_t consumedTarget) {
  if (consumedTarget > now) {
    now = consumedTarget;
  }
  const time_t today = now - now % kSecondsPerDay + kNoonUtc;
  return today > now ? today : today + kSecondsPerDay;
}
