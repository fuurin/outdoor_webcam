#include "slack_upload.h"
#include "wake_schedule.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <SD_MMC.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_sntp.h>
#include <time.h>
#include <memory>

// PlatformIOがファームウェアに埋め込んだ公開ルート証明書を参照する。
extern const char slackRootCa[] asm("_binary_cert_isrg_root_x1_pem_start");

namespace {

constexpr char kConfigPath[] = "/slack_wifi.json";
constexpr char kGetUploadUrl[] = "https://slack.com/api/files.getUploadURLExternal";
constexpr char kPostMessageUrl[] = "https://slack.com/api/chat.postMessage";
constexpr char kCompleteUploadUrl[] = "https://slack.com/api/files.completeUploadExternal";
constexpr int kMaxAttempts = 3;
constexpr unsigned long kTimeoutMs = 15000;
constexpr time_t kEarliestValidTime = 1704067200;  // 2024-01-01 UTC

// Unconfirmedは共有確定の成否が分からない状態。二重投稿を避けるため自動再試行の対象外とする。
enum class Result { Success, Retryable, Failed, Unconfirmed };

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

Result slackRequest(const char *stage, const char *url, const char *token,
                    const char *contentType, const String &body, JsonDocument &response,
                    bool completing = false) {
  WiFiClientSecure tls;
  HTTPClient http;
  if (!beginRequest(http, tls, url)) {
    Serial.printf("ERROR: %s request initialization failed.\n", stage);
    return Result::Failed;
  }
  // BotトークンはSlack Web APIのAuthorizationヘッダーに載せる。
  http.addHeader("Authorization", String("Bearer ") + token);
  http.addHeader("Content-Type", contentType);
  const int status = http.POST(body);
  if (status != HTTP_CODE_OK) {
    Serial.printf("ERROR: %s HTTP status %d.\n", stage, status);
    if (status < 0 || status >= 500) {
      return completing ? Result::Unconfirmed : Result::Retryable;
    }
    return Result::Failed;
  }

  // HTTP 200でもSlackが処理を拒否することがあるため、JSONのokも確認する。
  if (deserializeJson(response, http.getString()) || !response["ok"].is<bool>()) {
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
  WiFiClientSecure tls;
  HTTPClient http;
  if (!beginRequest(http, tls, url)) {
    Serial.println("ERROR: JPEG upload initialization failed.");
    return Result::Failed;
  }
  // 発行されたURLへJPEGの生バイトを送る。このリクエストではBotトークンを渡さない。
  http.addHeader("Content-Type", "application/octet-stream");
  const int status = http.POST(jpeg, jpegSize);
  if (status == HTTP_CODE_OK) {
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
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("ERROR: Wi-Fi disconnected.");
    return Result::Retryable;
  }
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

bool loadWifiSettings(JsonDocument &settings) {
  // 認証情報は実行時にmicroSDから読み込み、ログには値を含めない。
  File config = SD_MMC.open(kConfigPath, FILE_READ);
  if (!config || config.isDirectory() || config.size() > 2048) {
    Serial.println("ERROR: Could not read /slack_wifi.json (maximum 2048 bytes).");
    return false;
  }

  const auto parseError = deserializeJson(settings, config);
  const char *ssid = settings["wifi_ssid"] | "";
  const char *password = settings["wifi_password"] | "";
  if (parseError || !ssid[0] || strlen(ssid) > 32 ||
      !settings["wifi_password"].is<const char *>() || strlen(password) > 64) {
    Serial.println("ERROR: /slack_wifi.json has invalid Wi-Fi settings.");
    return false;
  }
  return true;
}

bool validSlackSettings(const char *token, const char *channel) {
  if (strncmp(token, "xoxb-", 5) != 0 || !token[5] ||
      strspn(token, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-") != strlen(token) ||
      !channel[0] || strspn(channel, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != strlen(channel)) {
    Serial.println("ERROR: /slack_wifi.json has invalid Slack settings.");
    return false;
  }
  return true;
}

}  // namespace

bool syncWifiClock() {
  JsonDocument settings;
  if (!loadWifiSettings(settings)) {
    return false;
  }
  bool timeSynced = false;
  connectWifi(settings["wifi_ssid"], settings["wifi_password"], timeSynced);
  return timeSynced;
}

void sendStartupNoticeToSlack(time_t bootUtc, bool timeSynced, const StartupPower &power) {
  const time_t now = time(nullptr);
  if (WiFi.status() != WL_CONNECTED || now < kEarliestValidTime) {
    Serial.println("ERROR: Startup notice requires Wi-Fi and a valid TLS clock.");
    return;
  }
  JsonDocument settings;
  if (!loadWifiSettings(settings)) {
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

void stopWifi() {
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
  if (!loadWifiSettings(settings)) {
    return timeSynced;
  }
  const char *ssid = settings["wifi_ssid"];
  const char *password = settings["wifi_password"];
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
  bool connectionReady = timeSynced;
  for (int attempt = 1; attempt <= kMaxAttempts; ++attempt) {
    Serial.printf("Slack upload attempt %d/%d.\n", attempt, kMaxAttempts);
    connectionReady = (connectionReady && WiFi.status() == WL_CONNECTED) ||
                      connectWifi(ssid, password, timeSynced);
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
