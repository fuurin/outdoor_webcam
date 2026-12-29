# Step 3: microSD読み書き

状態: **完了**

## 目的

AXP2101からmicroSDへ給電し、マウント、作成、読み込み、削除を確認する。

## 準備

Arduino IDEのLibrary Managerで `XPowersLib` をインストールする。

## スケッチ

```cpp
#include <Arduino.h>
#include <Wire.h>
#include <FS.h>
#include <SD_MMC.h>
#define XPOWERS_CHIP_AXP2101
#include <XPowersLib.h>

#define I2C_SDA 15
#define I2C_SCL 7
#define SDMMC_CLK 38
#define SDMMC_CMD 39
#define SDMMC_DATA 40

XPowersPMU PMU;

void setup() {
  Serial.begin(115200);
  while (!Serial) delay(10);
  Wire.begin(I2C_SDA, I2C_SCL);

  if (!PMU.begin(Wire, AXP2101_SLAVE_ADDRESS, I2C_SDA, I2C_SCL)) {
    Serial.println("ERROR: PMU initialization failed.");
    while (true) delay(1000);
  }
  PMU.setALDO3Voltage(3300);
  PMU.enableALDO3();
  PMU.disableTSPinMeasure();
  delay(100);

  SD_MMC.setPins(SDMMC_CLK, SDMMC_CMD, SDMMC_DATA);
  if (!SD_MMC.begin("/sdcard", true) || SD_MMC.cardType() == CARD_NONE) {
    Serial.println("ERROR: SD card mount failed.");
    while (true) delay(1000);
  }

  File file = SD_MMC.open("/hello.txt", FILE_WRITE);
  file.println("Hello LILYGO!");
  file.close();

  file = SD_MMC.open("/hello.txt");
  while (file.available()) Serial.write(file.read());
  file.close();
  SD_MMC.remove("/hello.txt");
  Serial.println("\nAll tests completed.");
}

void loop() {}
```

## 結果

- カード容量: 1,876MB
- 合計容量: 1,875MB
- 使用量: 1,636MB
- `hello.txt` の作成、読み込み、削除に成功

参考: https://github.com/Xinyuan-LilyGO/LilyGo-T-SIM7080G/tree/master/examples/MinimalSDCardExample

## MacからmicroSDを読み書きする

T-SIM7080G-S3のUSB-CにMacをつないだ場合、このStepのスケッチではUSBシリアルが使える。ボードに挿したmicroSDをFinderで開くには、ESP32-S3をUSB Mass Storage Class（MSC）デバイスとして動作させるスケッチが必要。

### カードリーダーを使う

1. ボードの電源を切り、microSDを抜く。
2. MacのSDカードスロット（microSD→SD変換アダプター経由）またはUSBカードリーダーに挿し、Finderでファイルをコピー・編集する。
3. Finderでボリュームを取り出してからmicroSDを抜き、電源を切った状態のボードに戻す。

### ボードのUSB-Cを使う（実機未検証）

ESP32-S3に読み書き確認用のスケッチを書き込み、microSDを外部ドライブとしてMacに公開する。最初はバックアップ済みのFAT32のmicroSDで試す。

1. Arduino IDEでArduino ESP32コアの [SD2USBMSCサンプル](https://github.com/espressif/arduino-esp32/blob/3.3.7/libraries/SD_MMC/examples/SD2USBMSC/SD2USBMSC.ino) を別スケッチとして開く。
2. [Step 1](01_usb_serial.md) と同じくボードを `ESP32S3 Dev Module` にし、`Tools → USB Mode` を `USB-OTG (TinyUSB)`、`USB CDC On Boot` を `Enabled` にする。
3. このStepのスケッチから `XPowersLib` のインクルードとPMUの宣言、I²C・PMUの初期化を移し、SDのマウント前にAXP2101のALDO3から3.3 Vを供給する。SDのピン設定は `SD_MMC.setPins(38, 39, 40)`（CLK、CMD、D0）に置き換え、`SD_MMC.begin("/sdcard", true)` で1ビットモードを使う。USBを起動する前に `while (!Serial)` で待機すると接続が進まないため、この待機処理は入れない。
4. データ通信対応のUSBケーブルでMacとボードのUSB-Cをつなぎ、スケッチを書き込む。Finderの「場所」にボリュームが表示されたら、既存ファイルを読み込み、小さなテストファイルをコピーする。
5. Finderでボリュームを取り出し、USBを再接続してテストファイルを開けることを確認する。作業後もFinderで取り出してから、ケーブルを抜くか通常のスケッチに書き戻す。

Macに公開している間は、ESP32側で同じカードのファイルを開いたり、撮影画像を書き込んだりしない。接続中はディープスリープに入らないようにする。

参考資料

- [LILYGOのボード資料（USB-Cポートの用途）](https://github.com/Xinyuan-LilyGO/LilyGo-T-SIM7080G#3%EF%B8%8F%E2%83%A3-tips)
- [EspressifのUSB Mass Storage Class API](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/usb_msc.html)
