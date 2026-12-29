#include "lte_connection.h"

#if OUTDOOR_WEBCAM_LTE
#include <Network.h>
#include <WiFi.h>
#include <esp_modem_api.h>
#include <esp_netif_ppp.h>

namespace {
constexpr int kPowerKey = 41;
constexpr int kDtr = 42;
constexpr int kRx = 4;
constexpr int kTx = 5;
constexpr unsigned long kBootMs = 12000;
constexpr unsigned long kRegistrationMs = 90000;
constexpr unsigned long kPppMs = 30000;

}  // namespace

bool LteConnection::command(const char *command, const char *expected, int timeoutMs) {
  char reply[256]{};
  return esp_modem_at(modem_, command, reply, timeoutMs) == ESP_OK &&
         (!expected || strstr(reply, expected));
}

bool LteConnection::begin(const JsonDocument &settings) {
  constexpr char kApnChars[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-";
  const char *apn = settings["apn"] | "";
  const char *rat = settings["rat"] | "lte-m";
  const char *auth = settings["auth"] | "none";
  const char *user = settings["apn_user"] | "";
  const char *password = settings["apn_password"] | "";
  const bool pap = strcmp(auth, "pap") == 0;
  const bool nb = strcmp(rat, "nb-iot") == 0;
  if (!apn[0] || strlen(apn) > 100 || strspn(apn, kApnChars) != strlen(apn) ||
      (!nb && strcmp(rat, "lte-m") != 0) ||
      (!pap && strcmp(auth, "none") != 0) ||
      (pap && (!user[0] || !password[0] || strlen(user) > 100 || strlen(password) > 100))) {
    Serial.println("ERROR: Invalid LTE APN, RAT or authentication settings.");
    return false;
  }

  WiFi.persistent(false);
  if (WiFi.getMode() != WIFI_OFF && !WiFi.mode(WIFI_OFF)) {
    Serial.println("ERROR: Could not turn off Wi-Fi for LTE.");
    return false;
  }
  if (!Network.begin()) {
    Serial.println("ERROR: Could not initialize the ESP32 network stack.");
    return false;
  }
  const esp_netif_config_t config = ESP_NETIF_DEFAULT_PPP();
  netif_ = esp_netif_new(&config);
  if (!netif_ ||
      (pap && esp_netif_ppp_set_auth(netif_, NETIF_PPP_AUTHTYPE_PAP, user, password) != ESP_OK)) {
    Serial.println("ERROR: Could not configure PPP.");
    return false;
  }

  powered_ = true;  // Clean up even if a later PMU operation fails.
  pinMode(kPowerKey, OUTPUT);
  digitalWrite(kPowerKey, LOW);
  pinMode(kDtr, OUTPUT);
  digitalWrite(kDtr, LOW);
  if (!pmu_.setBLDO1Voltage(3300) || !pmu_.enableBLDO1() ||
      !pmu_.setDC3Voltage(3000) || !pmu_.enableDC3()) {
    Serial.println("ERROR: Could not power SIM7080G.");
    return false;
  }
  esp_modem_dte_config_t uart = ESP_MODEM_DTE_DEFAULT_CONFIG();
  uart.uart_config.port_num = UART_NUM_1;
  uart.uart_config.tx_io_num = kTx;
  uart.uart_config.rx_io_num = kRx;
  uart.uart_config.rts_io_num = -1;
  uart.uart_config.cts_io_num = -1;
  uart.uart_config.flow_control = ESP_MODEM_FLOW_CONTROL_NONE;
  uart.uart_config.rx_buffer_size = 4096;
  uart.dte_buffer_size = 2048;
  const esp_modem_dce_config_t device = ESP_MODEM_DCE_DEFAULT_CONFIG(apn);
  modem_ = esp_modem_new_dev(ESP_MODEM_DCE_SIM7070, &uart, &device, netif_);
  if (!modem_) {
    Serial.println("ERROR: Could not initialize modem UART.");
    return false;
  }
  if (!command("AT", nullptr, 500)) {
    digitalWrite(kPowerKey, HIGH);
    delay(1100);
    digitalWrite(kPowerKey, LOW);
  }
  const unsigned long bootStarted = millis();
  bool responsive = false;
  do {
    responsive = command("AT", nullptr, 500);
    if (!responsive) {
      delay(200);
    }
  } while (!responsive && millis() - bootStarted < kBootMs);

  if (!responsive || !command("ATE0")) {
    Serial.println("ERROR: SIM7080G did not respond.");
    return false;
  }
  if (!command("AT+CPIN?", "+CPIN: READY")) {
    Serial.println("ERROR: SIM missing or locked (CPIN is not READY).");
    return false;
  }
  Serial.println("SIM ready (CPIN).");
  const String context = String("AT+CGDCONT=1,\"IP\",\"") + apn + "\"";
  if (!command("AT+CFUN=0", nullptr, 10000) || !command("AT+CNMP=38") ||
      !command(nb ? "AT+CMNB=2" : "AT+CMNB=1") || !command(context.c_str()) ||
      !command("AT+CEREG=0") ||
      !command("AT+CFUN=1", nullptr, 10000)) {
    Serial.println("ERROR: SIM7080G rejected LTE configuration.");
    return false;
  }
  Serial.printf("Waiting for LTE registration (%s).\n", rat);
  const unsigned long registrationStarted = millis();
  bool attached = false;
  int lastRegistrationStatus = -1;
  do {
    char reply[256]{};
    int mode = 0;
    int status = 0;
    if (esp_modem_at(modem_, "AT+CEREG?", reply, 1000) == ESP_OK) {
      const char *registration = strstr(reply, "+CEREG:");
      if (registration && sscanf(registration, "+CEREG: %d,%d", &mode, &status) == 2) {
        lastRegistrationStatus = status;
        if (status == 3) {
          Serial.println("ERROR: LTE registration denied.");
          return false;
        }
        attached = (status == 1 || status == 5) && command("AT+CGATT?", "+CGATT: 1");
      }
    }
    if (!attached) {
      delay(1000);
    }
  } while (!attached && millis() - registrationStarted < kRegistrationMs);
  if (!attached) {
    char reply[256]{};
    int packetAttached = -1;
    int signal = -1;
    if (esp_modem_at(modem_, "AT+CGATT?", reply, 1000) == ESP_OK) {
      const char *field = strstr(reply, "+CGATT:");
      if (field) {
        sscanf(field, "+CGATT: %d", &packetAttached);
      }
    }
    if (esp_modem_at(modem_, "AT+CSQ", reply, 1000) == ESP_OK) {
      const char *field = strstr(reply, "+CSQ:");
      if (field) {
        sscanf(field, "+CSQ: %d", &signal);
      }
    }
    Serial.printf("ERROR: LTE packet attachment timed out (CEREG=%d, CGATT=%d, CSQ=%d).\n",
                  lastRegistrationStatus, packetAttached, signal);
    return false;
  }
  Serial.println("LTE packet attached. Starting PPP.");
  dataMode_ = esp_modem_set_mode(modem_, ESP_MODEM_MODE_DATA) == ESP_OK;
  if (!dataMode_) {
    Serial.println("ERROR: SIM7080G rejected PPP data mode.");
    return false;
  }
  esp_netif_ip_info_t ip{};
  const unsigned long pppStarted = millis();
  do {
    if (esp_netif_get_ip_info(netif_, &ip) == ESP_OK && ip.ip.addr &&
        esp_netif_set_default_netif(netif_) == ESP_OK) {
      Serial.println("LTE PPP connected.");
      return true;
    }
    delay(100);
  } while (millis() - pppStarted < kPppMs);
  Serial.println("ERROR: LTE PPP address negotiation timed out.");
  return false;
}

LteConnection::~LteConnection() {
  if (modem_) {
    if (!dataMode_ || esp_modem_set_mode(modem_, ESP_MODEM_MODE_COMMAND) == ESP_OK) {
      char reply[256]{};
      if (esp_modem_at_raw(modem_, "AT+CPOWD=1\r", reply, "DOWN", "ERROR", 5000) == ESP_OK) {
        Serial.println("SIM7080G acknowledged shutdown.");
      }
    }
    esp_modem_destroy(modem_);
  }
  if (netif_) {
    esp_netif_destroy(netif_);
  }
  if (powered_) {
    const bool dc3Off = pmu_.disableDC3();
    const bool levelShifterOff = pmu_.disableBLDO1();
    pinMode(kTx, INPUT);
    pinMode(kRx, INPUT);
    pinMode(kDtr, INPUT);
    pinMode(kPowerKey, INPUT);
    Serial.println(dc3Off && levelShifterOff ? "Modem power rails disabled." :
                   "ERROR: Could not turn off all modem power rails.");
  }
}
#endif
