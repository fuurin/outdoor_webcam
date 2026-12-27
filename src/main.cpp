#include <Arduino.h>
#include <SD_MMC.h>
#include <Wire.h>
#if OUTDOOR_WEBCAM_LTE
#include <esp_psram.h>
#else
#include <esp32s3/spiram.h>
#endif
#include <esp_attr.h>
#include <esp_camera.h>
#include <esp_sleep.h>
#include <esp_system.h>
#include <time.h>

#include "slack_upload.h"
#include "wake_schedule.h"

#define XPOWERS_CHIP_AXP2101
#include <XPowersLib.h>

#ifndef OUTDOOR_WEBCAM_SLEEP_SECONDS
#define OUTDOOR_WEBCAM_SLEEP_SECONDS 86400
#endif

namespace {

constexpr uint64_t kSleepSeconds = OUTDOOR_WEBCAM_SLEEP_SECONDS;
// タイマー起床をまたいで、今回の起床に割り当てた目標時刻を保持する。
RTC_DATA_ATTR time_t scheduledWakeUtc = 0;
RTC_DATA_ATTR time_t firstWakeUtc = 0;
constexpr time_t kEarlyWakeToleranceSeconds = 60;

constexpr time_t earlyWakeDelay(time_t target, time_t now) {
  return target - now > kEarlyWakeToleranceSeconds ? target - now : 0;
}

uint64_t nextSleepSeconds(bool timeSynced) {
  if (kSleepSeconds != kSecondsPerDay) {
    return kSleepSeconds;
  }
  if (!timeSynced) {
    if (scheduledWakeUtc != 0) {
      scheduledWakeUtc += kSecondsPerDay;
    }
    Serial.println("No fresh NTP sync. Using the 24-hour sleep interval.");
    return kSleepSeconds;
  }

  const time_t now = time(nullptr);
  scheduledWakeUtc = nextNoonJst(now, scheduledWakeUtc);

  struct tm targetJst{};
  const time_t localTarget = scheduledWakeUtc + kJstOffset;
  gmtime_r(&localTarget, &targetJst);
  char target[sizeof("2000-01-01 00:00:00")];
  strftime(target, sizeof(target), "%Y-%m-%d %H:%M:%S", &targetJst);
  Serial.printf("Next scheduled wake-up: %s JST.\n", target);
  return scheduledWakeUtc - now;
}

constexpr int kPmuSda = 15;
constexpr int kPmuScl = 7;
constexpr int kSdClock = 38;
constexpr int kSdCommand = 39;
constexpr int kSdData = 40;
constexpr size_t kExpectedPsramBytes = 8U * 1024U * 1024U;
// 撮影設定は優先順に試す。JPEG品質値が小さいほど圧縮が弱くなる。
struct CaptureProfile {
  const char *name;
  framesize_t frameSize;
  int jpegQuality;
  gainceiling_t gainCeiling;
};

// Lower JPEG quality values encode more detail and can produce larger frames.
constexpr CaptureProfile kCaptureProfiles[] = {
    {"UXGA high quality", FRAMESIZE_UXGA, 6, GAINCEILING_8X},
    {"UXGA", FRAMESIZE_UXGA, 10, GAINCEILING_8X},
    {"XGA", FRAMESIZE_XGA, 6, GAINCEILING_8X},
};
constexpr int kPhotoExposureBias = 2;  // OV2640 auto-exposure target, -2 to +2.
constexpr unsigned long kExposureSettleMs = 1500;
struct Photo {
  char path[sizeof("/step7-00000000.jpg")];
  size_t width;
  size_t height;
};

XPowersPMU pmu;

bool powerCamera() {
  // ALDO1, ALDO2 and ALDO4 power the camera.
  if (!pmu.setALDO1Voltage(1800) || !pmu.setALDO2Voltage(2800) ||
      !pmu.setALDO4Voltage(3000) || !pmu.enableALDO1() ||
      !pmu.enableALDO2() || !pmu.enableALDO4()) {
    return false;
  }
  delay(100);
  return true;
}

void powerOffCamera() {
  const bool aldo1Off = pmu.disableALDO1();
  const bool aldo2Off = pmu.disableALDO2();
  const bool aldo4Off = pmu.disableALDO4();
  if (!aldo1Off || !aldo2Off || !aldo4Off) {
    Serial.println("ERROR: Could not turn off all camera power rails.");
  }
}

esp_err_t initCamera(const CaptureProfile &profile) {
  // 基板の配線に合わせて、OV2640の制御・同期・8ビット画像データ端子を指定する。
  camera_config_t config{};
  config.pin_pwdn = -1;
  config.pin_reset = 18;
  config.pin_xclk = 8;
  config.pin_sccb_sda = 2;
  config.pin_sccb_scl = 1;
  config.pin_d0 = 14;
  config.pin_d1 = 47;
  config.pin_d2 = 48;
  config.pin_d3 = 21;
  config.pin_d4 = 13;
  config.pin_d5 = 11;
  config.pin_d6 = 10;
  config.pin_d7 = 9;
  config.pin_vsync = 16;
  config.pin_href = 17;
  config.pin_pclk = 12;
  // LEDCで20 MHzのカメラクロックを生成し、センサーからJPEGを受け取る。
  config.xclk_freq_hz = 20000000;
  config.ledc_timer = LEDC_TIMER_0;
  config.ledc_channel = LEDC_CHANNEL_0;
  config.pixel_format = PIXFORMAT_JPEG;
  config.frame_size = profile.frameSize;
  config.jpeg_quality = profile.jpegQuality;
  // フレームバッファをPSRAMに2枚確保し、直近のフレームを取得する。
  config.fb_location = CAMERA_FB_IN_PSRAM;
  config.fb_count = 2;
  config.grab_mode = CAMERA_GRAB_LATEST;

  const esp_err_t status = esp_camera_init(&config);
  if (status != ESP_OK) {
    return status;
  }

  // 露光時間とゲインは自動調整に任せ、目標の明るさとゲイン上限を指定する。
  sensor_t *sensor = esp_camera_sensor_get();
  if (!sensor || sensor->set_exposure_ctrl(sensor, 1) != 0 ||
      sensor->set_gain_ctrl(sensor, 1) != 0 ||
      sensor->set_gainceiling(sensor, profile.gainCeiling) != 0 ||
      sensor->set_ae_level(sensor, kPhotoExposureBias) != 0) {
    Serial.println("ERROR: Could not configure automatic exposure.");
    esp_camera_deinit();
    return ESP_FAIL;
  }

  // 自動露出が追従する時間を確保する。
  delay(kExposureSettleMs);
  // Discard the queued frame so the saved JPEG comes from a fresh capture.
  camera_fb_t *queued = esp_camera_fb_get();
  if (!queued) {
    Serial.println("ERROR: No camera frame after exposure warm-up.");
    esp_camera_deinit();
    return ESP_ERR_TIMEOUT;
  }
  esp_camera_fb_return(queued);
  return ESP_OK;
}

camera_fb_t *captureWithFallback(int &jpegQuality) {
  // 各設定でカメラを初期化し、失敗したら次の設定へ進む。
  for (const CaptureProfile &profile : kCaptureProfiles) {
    Serial.printf("Trying camera profile: %s (JPEG quality %d).\n",
                  profile.name, profile.jpegQuality);
    const esp_err_t status = initCamera(profile);
    if (status != ESP_OK) {
      Serial.printf("Camera profile %s failed (%s).\n", profile.name,
                    esp_err_to_name(status));
      continue;
    }

    camera_fb_t *frame = esp_camera_fb_get();
    if (frame) {
      // 保存ログに使用した品質値を残す。フレームの返却は保存処理が担当する。
      jpegQuality = profile.jpegQuality;
      return frame;
    }
    Serial.printf("Camera profile %s timed out during capture.\n", profile.name);
    esp_camera_deinit();
  }
  return nullptr;
}

bool savePhoto(camera_fb_t *frame, int jpegQuality, Photo &photo) {
  // 再起動や送信失敗後も、以前に保存した画像を上書きしないファイル名を選ぶ。
  do {
    snprintf(photo.path, sizeof(photo.path), "/step7-%08lx.jpg",
             static_cast<unsigned long>(esp_random()));
  } while (SD_MMC.exists(photo.path));

  // フレームを返却する前にJPEGの長さと画像の寸法を控える。
  const size_t expectedBytes = frame->len;
  const size_t width = frame->width;
  const size_t height = frame->height;
  File file = SD_MMC.open(photo.path, FILE_WRITE);
  if (!file) {
    esp_camera_fb_return(frame);
    Serial.printf("ERROR: Could not open %s for writing.\n", photo.path);
    return false;
  }

  const size_t written = file.write(frame->buf, expectedBytes);
  file.close();
  esp_camera_fb_return(frame);

  // 書き込みが途中で止まったファイルを除去する。
  if (written != expectedBytes) {
    SD_MMC.remove(photo.path);
    Serial.printf("ERROR: Wrote %zu of %zu bytes.\n", written, expectedBytes);
    return false;
  }

  // ファイルを開き直し、カード上のサイズが受信したフレームと一致するか確認する。
  File saved = SD_MMC.open(photo.path, FILE_READ);
  const bool verified = saved && saved.size() == expectedBytes;
  saved.close();
  if (!verified) {
    Serial.printf("ERROR: Could not verify the saved size of %s.\n", photo.path);
    return false;
  }

  Serial.printf("Saved %s (%zu x %zu, %zu bytes, JPEG quality %d).\n",
                photo.path, width, height, written, jpegQuality);
  photo.width = width;
  photo.height = height;
  return true;
}

bool capturePhoto(Photo &photo, unsigned long &captureMs) {
#if OUTDOOR_WEBCAM_LTE
  const size_t psramBytes = psramFound() ? esp_psram_get_size() : 0;
#else
  const size_t psramBytes = psramFound() ? esp_spiram_get_size() : 0;
#endif
  Serial.printf("PSRAM: %zu bytes\n", psramBytes);
  if (psramBytes != kExpectedPsramBytes) {
    Serial.println("ERROR: Expected 8 MB OPI PSRAM.");
    return false;
  }
  if (!powerCamera()) {
    Serial.println("ERROR: Could not power camera via AXP2101.");
    return false;
  }

  int jpegQuality = 0;
  camera_fb_t *frame = captureWithFallback(jpegQuality);
  if (!frame) {
    Serial.println("ERROR: Camera capture failed for all profiles.");
    return false;
  }
  captureMs = millis();
  const bool saved = savePhoto(frame, jpegQuality, photo);
  esp_camera_deinit();
  return saved;
}

StartupPower readStartupPower() {
  const bool vbusPresent = pmu.isVbusIn();
  uint16_t batteryMillivolts = 0;
  if (pmu.enableBattVoltageMeasure()) {
    // 周辺機器やWi-Fiを起動する前にADCの測定を待つ。
    delay(100);
    const uint16_t measured = pmu.getBattVoltage();
    if (measured > 0 && measured <= 5000) {
      batteryMillivolts = measured;
    }
    pmu.disableBattVoltageMeasure();
  }
  return {batteryMillivolts, vbusPresent};
}

uint64_t runCycle(unsigned long bootMs, bool timerWake) {
  if (!pmu.begin(Wire, AXP2101_SLAVE_ADDRESS, kPmuSda, kPmuScl)) {
    Serial.println("ERROR: Could not initialize AXP2101.");
    firstWakeUtc = 0;
    return nextSleepSeconds(false);
  }

  // 起動時はモデム、レベル変換、GNSSの給電を止める。
  const bool modemOff = pmu.disableDC3();
  const bool gnssOff = pmu.disableBLDO2();
  const bool levelShifterOff = pmu.disableBLDO1();
  if (!modemOff || !gnssOff || !levelShifterOff) {
    Serial.println("ERROR: Could not turn off all modem power rails.");
  }

  pmu.disableTSPinMeasure();
  const StartupPower power = readStartupPower();
  bool timeSynced = false;
  time_t sleepAgainSeconds = 0;
  if (!pmu.setALDO3Voltage(3300) || !pmu.enableALDO3()) {
    Serial.println("ERROR: Could not power microSD via AXP2101.");
  } else {
    delay(100);
    if (!SD_MMC.setPins(kSdClock, kSdCommand, kSdData) ||
        !SD_MMC.begin("/sdcard", true)) {
      Serial.println("ERROR: Could not mount microSD in 1-bit mode.");
    } else {
#if OUTDOOR_WEBCAM_LTE
      JsonDocument lteSettings;
      LteConnection lte(pmu);
      bool connected = false;
#endif
      // 通常版は撮影前に同期し、タイマー起床では早着を確認する。
      if (kSleepSeconds == kSecondsPerDay) {
#if OUTDOOR_WEBCAM_LTE
        timeSynced = syncLteClock(lte, lteSettings, connected);
#else
        timeSynced = syncWifiClock();
#endif
        if (timeSynced && scheduledWakeUtc != 0 && firstWakeUtc == 0) {
          sleepAgainSeconds = earlyWakeDelay(scheduledWakeUtc, time(nullptr));
        }
      }

      const time_t bootUtc = timeSynced ? time(nullptr) - (millis() - bootMs) / 1000 : 0;
      const bool startupNoticeOnly = kSleepSeconds == kSecondsPerDay && !timerWake &&
                                     (!timeSynced || !isNoonMinuteJst(bootUtc));
      if (startupNoticeOnly) {
        Serial.println("Startup outside the noon capture window or time unknown. Skipping capture.");
#if OUTDOOR_WEBCAM_LTE
        if (connected) {
          sendStartupNoticeToSlack(bootUtc, timeSynced, power);
        }
#else
        sendStartupNoticeToSlack(bootUtc, timeSynced, power);
#endif
      } else if (sleepAgainSeconds == 0) {
        Photo photo{};
        unsigned long captureMs = 0;
        const bool saved = capturePhoto(photo, captureMs);
        powerOffCamera();
        if (saved) {
          const CaptureTiming timing{
              bootMs, captureMs, kSleepSeconds, scheduledWakeUtc, firstWakeUtc, power};
#if OUTDOOR_WEBCAM_LTE
          if (kSleepSeconds != kSecondsPerDay) {
            timeSynced = syncLteClock(lte, lteSettings, connected);
          }
          if (!connected) {
            Serial.println("ERROR: Slack upload failed.");
            Serial.printf("JPEG retained on microSD: %s\n", photo.path);
          } else {
            timeSynced = sendPhotoToSlack(photo.path, photo.width, photo.height, timeSynced, timing);
          }
#else
          timeSynced = sendPhotoToSlack(photo.path, photo.width, photo.height, timeSynced, timing);
#endif
        }
      }
#if OUTDOOR_WEBCAM_LTE
      stopNetwork();
#endif
    }
  }

#if !OUTDOOR_WEBCAM_LTE
  stopNetwork();
#endif
  SD_MMC.end();
  if (!pmu.disableALDO3()) {
    Serial.println("ERROR: Could not turn off microSD power.");
  }
  if (sleepAgainSeconds > 0) {
    firstWakeUtc = time(nullptr) - (millis() - bootMs) / 1000;
    Serial.printf("Early wake-up. Deferring capture for %lld seconds.\n",
                  static_cast<long long>(sleepAgainSeconds));
    return sleepAgainSeconds;
  }
  firstWakeUtc = 0;
  return nextSleepSeconds(timeSynced);
}

}  // namespace

void setup() {
  const unsigned long started = millis();
  Serial.begin(115200);
  while (!Serial && millis() - started < 3000) {
    delay(10);
  }

  const auto wakeupCause = esp_sleep_get_wakeup_cause();
  const bool timerWake = wakeupCause == ESP_SLEEP_WAKEUP_TIMER;
  if (timerWake) {
    Serial.println("Wake-up reason: timer");
  } else {
    scheduledWakeUtc = 0;
    firstWakeUtc = 0;
    Serial.printf("Wake-up reason: non-timer (%d)\n", static_cast<int>(wakeupCause));
  }

  const uint64_t sleepSeconds = runCycle(started, timerWake);
  const esp_err_t status = esp_sleep_enable_timer_wakeup(sleepSeconds * 1000000ULL);
  if (status != ESP_OK) {
    Serial.printf("ERROR: Could not configure timer wake-up (%s).\n",
                  esp_err_to_name(status));
    return;
  }

  Serial.printf("Entering DeepSleep for %llu seconds (awake for %lu ms).\n",
                static_cast<unsigned long long>(sleepSeconds), millis() - started);
  Serial.flush();
  esp_deep_sleep_start();
}

void loop() {
  // タイマー設定エラー時に撮影を繰り返さず待機する。
  delay(1000);
}
