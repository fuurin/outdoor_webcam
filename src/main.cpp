#include <Arduino.h>
#include <SD_MMC.h>
#include <Wire.h>
#include <esp32s3/spiram.h>
#include <esp_camera.h>

#define XPOWERS_CHIP_AXP2101
#include <XPowersLib.h>

namespace {

constexpr int kPmuSda = 15;
constexpr int kPmuScl = 7;
constexpr int kSdClock = 38;
constexpr int kSdCommand = 39;
constexpr int kSdData = 40;
constexpr size_t kExpectedPsramBytes = 8U * 1024U * 1024U;
constexpr char kPhotoPath[] = "/step5_photo.jpg";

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

  pmu.disableTSPinMeasure();
  delay(100);
  return true;
}

esp_err_t initCamera() {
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
  config.xclk_freq_hz = 20000000;
  config.ledc_timer = LEDC_TIMER_0;
  config.ledc_channel = LEDC_CHANNEL_0;
  config.pixel_format = PIXFORMAT_JPEG;
  config.frame_size = FRAMESIZE_QVGA;
  config.jpeg_quality = 10;
  config.fb_location = CAMERA_FB_IN_PSRAM;
  config.fb_count = 2;
  config.grab_mode = CAMERA_GRAB_LATEST;

  return esp_camera_init(&config);
}

void captureAndSave() {
  camera_fb_t *frame = esp_camera_fb_get();
  if (!frame) {
    Serial.println("ERROR: Camera capture failed.");
    return;
  }

  const size_t expectedBytes = frame->len;
  const size_t width = frame->width;
  const size_t height = frame->height;
  File file = SD_MMC.open(kPhotoPath, FILE_WRITE);
  if (!file) {
    esp_camera_fb_return(frame);
    Serial.printf("ERROR: Could not open %s for writing.\n", kPhotoPath);
    return;
  }

  const size_t written = file.write(frame->buf, expectedBytes);
  file.close();
  esp_camera_fb_return(frame);

  if (written != expectedBytes) {
    SD_MMC.remove(kPhotoPath);
    Serial.printf("ERROR: Wrote %zu of %zu bytes.\n", written, expectedBytes);
    return;
  }

  File saved = SD_MMC.open(kPhotoPath, FILE_READ);
  const bool verified = saved && saved.size() == expectedBytes;
  saved.close();
  if (!verified) {
    Serial.printf("ERROR: Could not verify the saved size of %s.\n", kPhotoPath);
    return;
  }

  Serial.printf("Saved %s (%zu x %zu, %zu bytes).\n",
                kPhotoPath, width, height, written);
}

}  // namespace

void setup() {
  Serial.begin(115200);
  const unsigned long started = millis();
  while (!Serial && millis() - started < 3000) {
    delay(10);
  }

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

  if (!SD_MMC.setPins(kSdClock, kSdCommand, kSdData) ||
      !SD_MMC.begin("/sdcard", true)) {
    Serial.println("ERROR: Could not mount microSD in 1-bit mode.");
    return;
  }

  const esp_err_t cameraStatus = initCamera();
  if (cameraStatus != ESP_OK) {
    Serial.printf("ERROR: Camera initialization failed (%s).\n",
                  esp_err_to_name(cameraStatus));
    SD_MMC.end();
    return;
  }

  captureAndSave();
  esp_camera_deinit();
  SD_MMC.end();
}

void loop() {
  delay(1000);
}
