#include <Arduino.h>
#include <SD_MMC.h>
#include <Wire.h>
#include <esp32s3/spiram.h>
#include <esp_camera.h>
#include <esp_system.h>

#include "slack_upload.h"

#define XPOWERS_CHIP_AXP2101
#include <XPowersLib.h>

namespace {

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
// 撮影済みファイルの情報を、シリアルから送信を指示されるまで保持する。
char photoPath[sizeof("/step6-00000000.jpg")];
size_t photoWidth;
size_t photoHeight;
bool photoReady = false;

XPowersPMU pmu;

bool powerPeripherals() {
  if (!pmu.begin(Wire, AXP2101_SLAVE_ADDRESS, kPmuSda, kPmuScl)) {
    return false;
  }

  // ALDO1, ALDO2 and ALDO4 power the camera. ALDO3 powers the microSD.
  if (!pmu.setALDO1Voltage(1800) || !pmu.setALDO2Voltage(2800) ||
      !pmu.setALDO3Voltage(3300) || !pmu.setALDO4Voltage(3000) ||
      !pmu.enableALDO1() || !pmu.enableALDO2() ||
      !pmu.enableALDO3() || !pmu.enableALDO4()) {
    return false;
  }

  // TS端子の測定を無効にし、周辺機器の電源が安定するまで待つ。
  pmu.disableTSPinMeasure();
  delay(100);
  return true;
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

bool savePhoto(camera_fb_t *frame, int jpegQuality) {
  // 再起動や送信失敗後も、以前に保存した画像を上書きしないファイル名を選ぶ。
  do {
    snprintf(photoPath, sizeof(photoPath), "/step6-%08lx.jpg",
             static_cast<unsigned long>(esp_random()));
  } while (SD_MMC.exists(photoPath));

  // フレームを返却する前にJPEGの長さと画像の寸法を控える。
  const size_t expectedBytes = frame->len;
  const size_t width = frame->width;
  const size_t height = frame->height;
  File file = SD_MMC.open(photoPath, FILE_WRITE);
  if (!file) {
    esp_camera_fb_return(frame);
    Serial.printf("ERROR: Could not open %s for writing.\n", photoPath);
    return false;
  }

  const size_t written = file.write(frame->buf, expectedBytes);
  file.close();
  esp_camera_fb_return(frame);

  // 書き込みが途中で止まったファイルを除去する。
  if (written != expectedBytes) {
    SD_MMC.remove(photoPath);
    Serial.printf("ERROR: Wrote %zu of %zu bytes.\n", written, expectedBytes);
    return false;
  }

  // ファイルを開き直し、カード上のサイズが受信したフレームと一致するか確認する。
  File saved = SD_MMC.open(photoPath, FILE_READ);
  const bool verified = saved && saved.size() == expectedBytes;
  saved.close();
  if (!verified) {
    Serial.printf("ERROR: Could not verify the saved size of %s.\n", photoPath);
    return false;
  }

  Serial.printf("Saved %s (%zu x %zu, %zu bytes, JPEG quality %d).\n",
                photoPath, width, height, written, jpegQuality);
  photoWidth = width;
  photoHeight = height;
  return true;
}

}  // namespace

void setup() {
  Serial.begin(115200);
  // USBシリアルの接続を待つが、モニター未接続でも起動を続ける。
  const unsigned long started = millis();
  while (!Serial && millis() - started < 3000) {
    delay(10);
  }

  // フレームバッファと送信用JPEGに使うPSRAMが想定どおり認識されているか確認する。
  const size_t psramBytes = psramFound() ? esp_spiram_get_size() : 0;
  Serial.printf("PSRAM: %zu bytes\n", psramBytes);
  if (psramBytes != kExpectedPsramBytes) {
    Serial.println("ERROR: Expected 8 MB OPI PSRAM.");
    return;
  }

  if (!powerPeripherals()) {
    Serial.println("ERROR: Could not power camera and microSD via AXP2101.");
    return;
  }

  // 基板のCLK・CMD・DAT0配線に合わせてmicroSDを1ビットモードでマウントする。
  if (!SD_MMC.setPins(kSdClock, kSdCommand, kSdData) ||
      !SD_MMC.begin("/sdcard", true)) {
    Serial.println("ERROR: Could not mount microSD in 1-bit mode.");
    return;
  }

  int jpegQuality = 0;
  camera_fb_t *frame = captureWithFallback(jpegQuality);
  if (!frame) {
    Serial.println("ERROR: Camera capture failed for all profiles.");
    SD_MMC.end();
    return;
  }

  // 起動時に1枚保存してカメラを解放する。送信に備えてmicroSDはマウントしたままにする。
  photoReady = savePhoto(frame, jpegQuality);
  esp_camera_deinit();
  if (photoReady) {
    Serial.println("Enter s to send this JPEG to Slack.");
  } else {
    SD_MMC.end();
  }
}

void loop() {
  // 起動1回につき送信指示を1回受け付け、試行が終わったらmicroSDをアンマウントする。
  if (photoReady && Serial.available() && Serial.read() == 's') {
    photoReady = false;
    sendPhotoToSlack(photoPath, photoWidth, photoHeight);
    SD_MMC.end();
  }
  delay(20);
}
