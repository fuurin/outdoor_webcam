#include "slack_upload.h"
#include "wake_schedule.h"

#include <ArduinoJson.h>
#include <SD_MMC.h>
#include <WiFi.h>
#include <esp_sntp.h>
#include <time.h>
#include <memory>

#if OUTDOOR_WEBCAM_LTE
#include <esp_http_client.h>
#include <type_traits>
#else
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#endif

// PlatformIOがファームウェアに埋め込んだ公開ルート証明書を参照する。
extern const char slackRootCa[] asm("_binary_cert_isrg_root_x1_pem_start");

namespace {

#if OUTDOOR_WEBCAM_LTE
constexpr char kConfigPath[] = "/slack_lte.json";
#else
constexpr char kConfigPath[] = "/slack_wifi.json";
#endif
constexpr char kGetUploadUrl[] = "https://slack.com/api/files.getUploadURLExternal";
constexpr char kPostMessageUrl[] = "https://slack.com/api/chat.postMessage";
constexpr char kCompleteUploadUrl[] = "https://slack.com/api/files.completeUploadExternal";
constexpr int kMaxAttempts = 3;
constexpr int kHttpOk = 200;
constexpr unsigned long kTimeoutMs = 15000;
constexpr time_t kEarliestValidTime = 1704067200;  // 2024-01-01 UTC

// Unconfirmedは共有確定の成否が分からない状態。二重投稿を避けるため自動再試行の対象外とする。
enum class Result { Success, Retryable, Failed, Unconfirmed };

bool syncClock(bool &timeSynced) {
  // RTCに前回の時刻が残っていても、起床時刻の調整には今回の同期を確認する。
  if (!timeSynced) {
    configTime(0, 0, "pool.ntp.org", "time.google.com");
    const unsigned long syncStarted = millis();
    do {
      if (sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED &&
          time(nullptr) >= kEarliestValidTime) {
        timeSynced = true;
        break;
      }
      delay(100);
    } while (millis() - syncStarted < kTimeoutMs);

    if (!timeSynced) {
      Serial.println("ERROR: Time synchronization timed out.");
    }
  }
  // 前回の時刻が残っていれば、証明書を検証した上で送信を試みられる。
  return time(nullptr) >= kEarliestValidTime;
}

#if !OUTDOOR_WEBCAM_LTE
bool connectWifi(const char *ssid, const char *password, bool &timeSynced) {
  // Wi-Fi認証情報は実行中だけ使用し、フラッシュへの永続化を無効にする。
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  if (WiFi.status() != WL_CONNECTED) {
    WiFi.begin(ssid, password);
  }
  const unsigned long started = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - started < kTimeoutMs) {
    delay(100);
  }
  if (WiFi.status() != WL_CONNECTED) {
    Serial.printf("ERROR: Wi-Fi connection failed (status %d).\n", WiFi.status());
    return false;
  }
  return syncClock(timeSynced);
}

bool beginRequest(HTTPClient &http, WiFiClientSecure &tls, const char *url) {
  // ルート証明書で接続先を検証し、接続・応答の待機時間を制限する。
  tls.setCACert(slackRootCa);
  tls.setHandshakeTimeout(kTimeoutMs / 1000);
  http.setConnectTimeout(kTimeoutMs);
  http.setTimeout(kTimeoutMs);
  http.setReuse(false);
  // リダイレクトを無効にし、指定したURLにだけリクエストを送る。
  http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
  return http.begin(tls, url);
}

int post(const char *url, const char *token, const char *contentType,
         const uint8_t *body, size_t size, String *response) {
  WiFiClientSecure tls;
  HTTPClient http;
  if (!beginRequest(http, tls, url)) {
    return -1;
  }
  if (token) {
    http.addHeader("Authorization", String("Bearer ") + token);
  }
  http.addHeader("Content-Type", contentType);
  const int status = http.POST(const_cast<uint8_t *>(body), size);
  if (status == kHttpOk && response) {
    *response = http.getString();
  }
  return status;
}
#else
int post(const char *url, const char *token, const char *contentType,
         const uint8_t *body, size_t size, String *response) {
  constexpr unsigned long kRequestMs = 90000;
  constexpr size_t kMaxResponseBytes = 8192;
  const unsigned long started = millis();
  esp_http_client_config_t config{};
  config.url = url;
  config.cert_pem = slackRootCa;
  config.method = HTTP_METHOD_POST;
  config.timeout_ms = kTimeoutMs;
  config.disable_auto_redirect = true;
  using HttpHandle = std::remove_pointer<esp_http_client_handle_t>::type;
  std::unique_ptr<HttpHandle, decltype(&esp_http_client_cleanup)> http(
      esp_http_client_init(&config), esp_http_client_cleanup);
  if (!http) {
    return -1;
  }

  if (esp_http_client_set_header(http.get(), "Content-Type", contentType) != ESP_OK ||
      (token && esp_http_client_set_header(http.get(), "Authorization",
                                           (String("Bearer ") + token).c_str()) != ESP_OK) ||
      esp_http_client_open(http.get(), size) != ESP_OK) {
    return -1;
  }
  for (size_t offset = 0; offset < size;) {
    if (millis() - started >= kRequestMs) {
      return -1;
    }
    const size_t block = std::min(size - offset, size_t{1024});
    const int written = esp_http_client_write(http.get(),
        reinterpret_cast<const char *>(body + offset), block);
    if (written <= 0) {
      return -1;
    }
    offset += written;
  }

  if (millis() - started >= kRequestMs || esp_http_client_fetch_headers(http.get()) < 0) {
    return -1;
  }
  const int status = esp_http_client_get_status_code(http.get());
  if (status == kHttpOk && response) {
    char buffer[512];
    // Header parsing can already have buffered the entire response. Read until
    // the SDK has delivered those bytes to our caller as well.
    for (;;) {
      if (millis() - started >= kRequestMs) {
        return -1;
      }
      const int count = esp_http_client_read(http.get(), buffer, sizeof(buffer));
      if (count == 0) {
        return esp_http_client_is_complete_data_received(http.get()) ? status : -1;
      }
      if (count < 0 || response->length() + count > kMaxResponseBytes ||
          !response->concat(buffer, count)) {
        return -1;
      }
    }
  }
  return status;
}
#endif

Result slackRequest(const char *stage, const char *url, const char *token,
                    const char *contentType, const String &body, JsonDocument &response,
                    bool completing = false) {
  String payload;
  const int status = post(url, token, contentType,
                          reinterpret_cast<const uint8_t *>(body.c_str()),
                          body.length(), &payload);
  if (status != kHttpOk) {
    Serial.printf("ERROR: %s HTTP status %d.\n", stage, status);
    if (status < 0 || status >= 500) {
      return completing ? Result::Unconfirmed : Result::Retryable;
    }
    return Result::Failed;
  }

  // HTTP 200でもSlackが処理を拒否することがあるため、JSONのokも確認する。
  if (deserializeJson(response, payload) || !response["ok"].is<bool>()) {
    Serial.printf("ERROR: %s returned an invalid response.\n", stage);
    return completing ? Result::Unconfirmed : Result::Failed;
  }
  if (!response["ok"].as<bool>()) {
    // 既知のエラー名だけをログに出し、Slackの応答本文は出力しない。
    const char *error = response["error"] | "";
    for (const char *known : {"invalid_auth", "token_revoked", "missing_scope",
                             "channel_not_found", "not_in_channel", "invalid_arguments",
                             "file_not_found", "ratelimited"}) {
      if (strcmp(error, known) == 0) {
        Serial.printf("ERROR: %s rejected by Slack (%s).\n", stage, known);
        return Result::Failed;
      }
    }
    Serial.printf("ERROR: %s returned ok=false.\n", stage);
    return completing ? Result::Unconfirmed : Result::Failed;
  }
  return Result::Success;
}

Result transferJpeg(const char *url, uint8_t *jpeg, size_t jpegSize) {
  // JPEGの送信先にはBotトークンを渡さない。
  const int status = post(url, nullptr, "application/octet-stream", jpeg, jpegSize, nullptr);
  if (status == kHttpOk) {
    return Result::Success;
  }
  Serial.printf("ERROR: JPEG upload HTTP status %d.\n", status);
  return status < 0 || status >= 500 ? Result::Retryable : Result::Failed;
}

String formatJst(time_t utc) {
  const time_t local = utc + kJstOffset;
  struct tm jst{};
  gmtime_r(&local, &jst);
  char formatted[24];
  strftime(formatted, sizeof(formatted), "%Y-%m-%d %H:%M:%S", &jst);
  return String(formatted) + " JST";
}

String formatNextWake(time_t now, bool timeSynced, uint64_t sleepSeconds,
                      time_t consumedTarget) {
  if (timeSynced && sleepSeconds == kSecondsPerDay) {
    const time_t target = nextNoonJst(now, consumedTarget);
    return "\n次回起床目標: " + formatJst(target) +
           "\n次回起床まで（通知作成時点）: " + String(static_cast<unsigned long>(target - now)) + " 秒";
  }
  return "\n次回の予定スリープ: " + String(static_cast<unsigned long>(sleepSeconds)) + " 秒";
}

String formatStartupPower(const StartupPower &power) {
  String message = "\n起動時のバッテリー電圧: ";
  if (power.batteryMillivolts != 0) {
    message += String(power.batteryMillivolts) + " mV";
  } else {
    message += "取得不可";
  }
  message += power.vbusPresent ? "\n起動時のUSB給電（VBUS）: あり"
                               : "\n起動時のUSB給電（VBUS）: なし";
  return message;
}

String formatTiming(const CaptureTiming &timing, bool timeSynced) {
  String message;
  const unsigned long elapsedMs = millis();
  const time_t now = time(nullptr);
  if (timeSynced) {
    message += "\n起動（setup開始・概算）: " + formatJst(now - (elapsedMs - timing.bootMs) / 1000);
    message += "\n撮影（フレーム取得・概算）: " + formatJst(now - (elapsedMs - timing.captureMs) / 1000);
  } else {
    message += "\n起動・撮影時刻: NTP未同期";
    message += "\n起動から撮影まで: " + String(timing.captureMs - timing.bootMs) + " ms";
  }
  if (timing.firstWakeUtc != 0) {
    message += "\n二度寝前の起動（概算）: " + formatJst(timing.firstWakeUtc);
  } else {
    message += "\n二度寝: なし";
  }
  message += formatNextWake(now, timeSynced, timing.fallbackSleepSeconds, timing.consumedTarget);
  message += formatStartupPower(timing.power);
  return message;
}

Result uploadPhoto(uint8_t *jpeg, size_t jpegSize, const char *filename,
                   const char *token, const char *channel, size_t width, size_t height,
                   bool timeSynced, const CaptureTiming &timing) {

  // The generated filename contains only ASCII letters, digits, a hyphen and a dot.
  // 第1段階でアップロード先URLとファイルIDを発行してもらう。
  const String form = String("filename=") + filename + "&length=" + jpegSize;
  JsonDocument upload;
  Result result = slackRequest("getUploadURLExternal", kGetUploadUrl, token,
                               "application/x-www-form-urlencoded", form, upload);
  if (result != Result::Success) {
    return result;
  }
  const char *url = upload["upload_url"] | "";
  const char *fileId = upload["file_id"] | "";
  constexpr char kUploadPrefix[] = "https://files.slack.com/";
  if (strncmp(url, kUploadPrefix, sizeof(kUploadPrefix) - 1) != 0 || !fileId[0]) {
    Serial.println("ERROR: Slack returned an unexpected upload URL or missing file ID.");
    return Result::Failed;
  }

  // 第2段階で、検証したアップロード先へJPEGを送る。
  result = transferJpeg(url, jpeg, jpegSize);
  if (result != Result::Success) {
    return result;
  }

  // 第3段階でファイルをチャンネルに共有する。投稿には端末IDと撮影情報を添える。
  const uint64_t mac = ESP.getEfuseMac();
  char comment[144];
  snprintf(comment, sizeof(comment), "ESP32-S3 %04lX%08lX | %s | %zu x %zu | %zu bytes",
           static_cast<unsigned long>(mac >> 32), static_cast<unsigned long>(mac & 0xFFFFFFFF),
           filename, width, height, jpegSize);
  JsonDocument request;
  JsonObject entry = request["files"].to<JsonArray>().add<JsonObject>();
  entry["id"] = fileId;
  entry["title"] = filename;
  request["channel_id"] = channel;
  request["initial_comment"] = String(comment) + formatTiming(timing, timeSynced);
  String body;
  serializeJson(request, body);
  JsonDocument response;
  return slackRequest("completeUploadExternal", kCompleteUploadUrl, token,
                      "application/json", body, response, true);
}

bool loadSettings(JsonDocument &settings) {
  // 認証情報は実行時にmicroSDから読み込み、ログには値を含めない。
  File config = SD_MMC.open(kConfigPath, FILE_READ);
  if (!config || config.isDirectory() || config.size() > 2048) {
    Serial.printf("ERROR: Could not read %s (maximum 2048 bytes).\n", kConfigPath);
    return false;
  }

  const auto parseError = deserializeJson(settings, config);
  if (parseError) {
    Serial.printf("ERROR: Invalid JSON in %s.\n", kConfigPath);
    return false;
  }
#if !OUTDOOR_WEBCAM_LTE
  const char *ssid = settings["wifi_ssid"] | "";
  const char *password = settings["wifi_password"] | "";
  if (!ssid[0] || strlen(ssid) > 32 ||
      !settings["wifi_password"].is<const char *>() || strlen(password) > 64) {
    Serial.println("ERROR: /slack_wifi.json has invalid Wi-Fi settings.");
    return false;
  }
#endif
  return true;
}

bool validSlackSettings(const char *token, const char *channel) {
  if (strncmp(token, "xoxb-", 5) != 0 || !token[5] ||
      strspn(token, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-") != strlen(token) ||
      !channel[0] || strspn(channel, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != strlen(channel)) {
    Serial.printf("ERROR: %s has invalid Slack settings.\n", kConfigPath);
    return false;
  }
  return true;
}

}  // namespace

#if OUTDOOR_WEBCAM_LTE
bool syncLteClock(LteConnection &lte, JsonDocument &settings, bool &connected) {
  connected = loadSettings(settings) && lte.begin(settings);
  bool timeSynced = false;
  connected = connected && syncClock(timeSynced);
  return timeSynced;
}
#else
bool syncWifiClock() {
  JsonDocument settings;
  if (!loadSettings(settings)) {
    return false;
  }
  bool timeSynced = false;
  connectWifi(settings["wifi_ssid"], settings["wifi_password"], timeSynced);
  return timeSynced;
}

#endif

void sendStartupNoticeToSlack(time_t bootUtc, bool timeSynced, const StartupPower &power) {
  const time_t now = time(nullptr);
  if (now < kEarliestValidTime
#if !OUTDOOR_WEBCAM_LTE
      || WiFi.status() != WL_CONNECTED
#endif
  ) {
    Serial.println("ERROR: Startup notice requires a connection and a valid TLS clock.");
    return;
  }
  JsonDocument settings;
  if (!loadSettings(settings)) {
    return;
  }
  const char *token = settings["slack_bot_token"] | "";
  const char *channel = settings["slack_channel_id"] | "";
  if (!validSlackSettings(token, channel)) {
    return;
  }

  String message = "屋外カメラが起動しました。";
  message += timeSynced ? "\n起動（setup開始・概算）: " + formatJst(bootUtc)
                        : String("\n起動時刻: NTP未同期");
  message += formatNextWake(now, timeSynced, kSecondsPerDay, 0);
  message += formatStartupPower(power);

  JsonDocument request;
  request["channel"] = channel;
  request["text"] = message;
  String body;
  serializeJson(request, body);
  JsonDocument response;
  const Result result = slackRequest("chat.postMessage", kPostMessageUrl, token,
                                     "application/json", body, response, true);
  if (result == Result::Success) {
    Serial.println("Slack startup notice confirmed.");
  } else if (result == Result::Unconfirmed) {
    Serial.println("ERROR: Slack startup notice could not be confirmed.");
  }
}

void stopNetwork() {
  if (esp_sntp_enabled()) {
    esp_sntp_stop();
  }
  if (WiFi.getMode() != WIFI_OFF) {
    WiFi.mode(WIFI_OFF);
  }
}

bool sendPhotoToSlack(const char *path, size_t width, size_t height, bool timeSynced,
                      const CaptureTiming &timing) {
  JsonDocument settings;
  if (!loadSettings(settings)) {
    return timeSynced;
  }
#if !OUTDOOR_WEBCAM_LTE
  const char *ssid = settings["wifi_ssid"];
  const char *password = settings["wifi_password"];
#endif
  const char *token = settings["slack_bot_token"] | "";
  const char *channel = settings["slack_channel_id"] | "";
  if (!validSlackSettings(token, channel)) {
    return timeSynced;
  }

  // 保存済みJPEGをPSRAMへ一度読み込み、再試行でも同じバイト列を使う。
  File photo = SD_MMC.open(path, FILE_READ);
  if (!photo || !photo.size()) {
    Serial.println("ERROR: Could not open the saved JPEG for upload.");
    return timeSynced;
  }
  const size_t jpegSize = photo.size();
  std::unique_ptr<uint8_t, decltype(&free)> jpeg(
      static_cast<uint8_t *>(ps_malloc(jpegSize)), free);
  if (!jpeg || photo.read(jpeg.get(), jpegSize) != jpegSize) {
    Serial.println("ERROR: Could not load the saved JPEG into PSRAM.");
    return timeSynced;
  }
  photo.close();

  // 接続や共有確定前の一時エラーに限り、最大3回までアップロードを試みる。
  Result result = Result::Failed;
#if OUTDOOR_WEBCAM_LTE
  const bool connectionReady = true;
#else
  bool connectionReady = timeSynced;
#endif
  for (int attempt = 1; attempt <= kMaxAttempts; ++attempt) {
    Serial.printf("Slack upload attempt %d/%d.\n", attempt, kMaxAttempts);
#if !OUTDOOR_WEBCAM_LTE
    connectionReady = (connectionReady && WiFi.status() == WL_CONNECTED) ||
                      connectWifi(ssid, password, timeSynced);
#endif
    if (connectionReady) {
      result = uploadPhoto(jpeg.get(), jpegSize, path + 1, token, channel, width, height,
                           timeSynced, timing);
    } else {
      result = Result::Retryable;
    }
    if (result != Result::Retryable) {
      break;
    }
    if (attempt < kMaxAttempts) {
      delay(1000);
    }
  }
  if (result == Result::Success) {
    Serial.println("Slack share confirmed.");
  } else if (result == Result::Unconfirmed) {
    Serial.println("ERROR: Slack share could not be confirmed. Check the channel before resending.");
  } else {
    Serial.println("ERROR: Slack upload failed.");
  }
  Serial.printf("JPEG retained on microSD: %s\n", path);
  return timeSynced;
}
