# Step 5: PlatformIO Core（CLI）環境の導入

状態: **完了**

## 目的

Arduino IDEで確認したスケッチをPlatformIOへ移し、ターミナルからビルド・書き込み・シリアル監視を行う。ボード設定とライブラリ依存関係はリポジトリ直下の `platformio.ini` で管理する。

## 準備

1. macOSのターミナルで[公式インストーラー](https://docs.platformio.org/en/latest/core/installation/methods/installer-script.html)をダウンロードして実行する。インストールに成功したら、ダウンロードしたスクリプトを削除する。すでにCoreを導入済みならこの手順は省略できる。

   ```sh
   curl -fsSL -o get-platformio.py https://raw.githubusercontent.com/platformio/platformio-core-installer/master/get-platformio.py &&
     python3 get-platformio.py &&
     rm get-platformio.py
   ```

2. zshを使っている場合は `~/.zshrc` に次の行を追加する。PlatformIO用の `PATH` 設定がすでにある場合は、その行を置き換える。`PATH` に指定するのは `pio` が入っている `bin` ディレクトリ。

   ```sh
   export PATH="$HOME/.platformio/penv/bin:$PATH"
   ```

3. 設定を読み込み、`pio` と `git` が使えることを確認する。

   ```sh
   source ~/.zshrc
   command -v pio
   pio --version
   git --version
   ```

4. このリポジトリのルートに移動する。ルートがPlatformIOのプロジェクトディレクトリで、`platformio.ini` と `src/main.cpp` をそのまま使う。ビルド生成物やプロジェクトのライブラリはGit管理外の `.pio/` に置かれる。Coreと共通ツールチェーンは既定で `~/.platformio/` に置かれる。

## `platformio.ini` の作成と設定

`platformio.ini` はプロジェクトごとの設定ファイル。PlatformIO Coreをインストールしただけでは作成されない。新規プロジェクトでは [`pio project init`](https://docs.platformio.org/en/latest/userguide/project/cmd_init.html) がひな形を生成し、手動で作成することもできる。このリポジトリではルートに用意してあるファイルを編集し、`pio run` はその設定を読み込む。

| 設定 | このプロジェクトでの用途 |
|---|---|
| `[env:outdoor-webcam]` | `-e outdoor-webcam` で選ぶビルド環境。 |
| `platform`、`board`、`framework` | Espressif 32プラットフォームのバージョン、ESP32-S3のベースとなるボード定義、Arduinoフレームワークを指定する。 |
| `board_build.flash_mode`、`board_build.arduino.memory_type` | QIO FlashとOPI PSRAMを使う設定。`esp32-s3-devkitc-1` の既定値から変更している。 |
| `build_flags` | `ARDUINO_USB_CDC_ON_BOOT=1` でUSBシリアル、`BOARD_HAS_PSRAM` でArduinoのPSRAM初期化を有効にする。 |
| `monitor_speed` | シリアルモニターの速度を115200に設定する。 |
| `lib_deps` | AXP2101の制御に使う `XPowersLib` のバージョンを固定する。初回ビルド時に `.pio/libdeps/` に取得される。 |

## ビルド・書き込み・シリアル監視

[Step 1](01_usb_serial.md) の確認用スケッチでは、この手順で `Hello LILYGO!` と1秒ごとの `Running...` が表示されることを確認済み。現在の `src/main.cpp` は撮影・保存の確認用スケッチなので、下記の撮影ログが出る。

1. リポジトリ直下でビルドする。

   ```sh
   pio run -e outdoor-webcam
   ```

2. ボードをUSB接続してポートを確認し、ファームウェアを書き込む。

   ```sh
   pio device list
   pio run -e outdoor-webcam --target upload
   ```

3. `platformio.ini` の `monitor_speed = 115200` でシリアルログを開く。

   ```sh
   pio device monitor -e outdoor-webcam
   ```

   ポートを明示する場合は、一覧に出た実際のパスを、書き込みには `--upload-port`、モニターには `--port` で指定する。書き込み後にUSBポートが変わった場合は、`pio device list` で確認し直す。

4. モニターを開いた状態でボードのRSTを押すと、起動時のログを確認できる。モニターは `Ctrl+C` で終了する。

## OV2640撮影とmicroSD保存の確認

1. 電源を切った状態で、[Step 4](04_camera_sd.md) の手順でOV2640を接続し、microSDを挿入する。
2. 上のCLI手順で書き込む。`src/main.cpp` は起動ごとにJPEGを1枚撮影する。シリアルモニターを開いてからRSTを押し、`PSRAM: 8388608 bytes` と `Saved /step5_photo.jpg (320 x 240, ... bytes).` が出ることを確認する。
3. 電源を切ってmicroSDを取り出し、`step5_photo.jpg` をMacで開く。この確認用ファイルは撮影のたびに上書きされる。

## 完了条件

- CLIでビルド・書き込み・シリアル監視ができ、Step 1のシリアル出力を確認できる。
- 8MB OPI PSRAMが認識され、Step 4と同様にOV2640で撮影してmicroSDにJPEGを保存できる。
- 実機で確認したボード設定とライブラリ依存関係が `platformio.ini` に記録されている。

## 結果

- PlatformIO CoreのCLIでビルド・書き込みを行い、USBシリアル出力を確認した。
- LILYGO実機でOV2640による撮影とmicroSDへのJPEG保存を確認した。
