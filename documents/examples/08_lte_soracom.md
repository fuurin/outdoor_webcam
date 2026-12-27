# Step 8 — SIM7080GでJPEGをSlackに送る

LILYGO T-SIM7080G-S3で撮影・保存したJPEGを、SIM7080Gのデータ回線からSlackに共有する。手持ちのNUROモバイルのnano SIMで初回試験を実施した。次は入手済みのSORACOM SIMでLTE-Mを試す。

## 手持ちSIMの対応条件

nano SIMはカードの物理サイズ。SIM7080Gの無線方式はLTE-M（Cat-M1）とNB-IoT（NB1/NB2）。スマートフォンで一般的なLTEや5Gで通信できるSIMでも、その契約にLTE-MまたはNB-IoTの利用権があるかは別途確認する。SIMComの仕様で、SIM7080Gは以下のバンドに対応する。[SIMCom SIM7080G製品仕様](https://www.simcom.com/product/SIM7080G.html)

| 方式 | 対応バンド |
| --- | --- |
| LTE-M | B1, B2, B3, B4, B5, B8, B12, B13, B14, B18, B19, B20, B25, B26, B27, B28, B66, B85 |
| NB-IoT | B1, B2, B3, B4, B5, B8, B12, B13, B18, B19, B20, B25, B26, B28, B66, B71, B85 |

1. SIMの契約先とプラン名、MVNOなら接続先回線を確認する。契約先の資料または問い合わせで、現在のプランでLTE-M/NB-IoTのIPデータ通信を使えるか、持ち込みのSIM7080Gと搭載ファームウェアが対象か、端末認定やIMEI登録が必要かを確認する。
2. 設置地点の対象方式の提供エリアとバンドを調べ、上表と照合する。国内の例として、ドコモのIoT向け資料はLTE-MにB1/B19への対応を求めている。ドコモは2020年にNB-IoTを終了した。KDDIのLTE-Mエリア資料は800 MHz帯のエリアを案内している。[ドコモのIoT対応周波数帯](https://www.docomo.ne.jp/biz/binary/pdf/support/iot/shuhasutai_list.pdf) · [ドコモのNB-IoT提供終了](https://www.docomo.ne.jp/info/news_release/2020/03/30_01.html) · [KDDIのLTE-M提供エリア](https://biz.kddi.com/service/iot-lpwa/area/)
3. 当該プランのAPN、PDPタイプ、認証方式、必要ならユーザー名とパスワードを契約先から確認する。実装はIPv4 PDPとPPPのPAPまたは認証指定なしに対応する。使用するAPNにはSlackへのHTTPS（TCP 443）と、コールドブート時の時刻取得に使うDNSおよびNTP（UDP 123）の疎通が必要。
4. 契約先がLTE-Mを提供していれば、初回は `lte-m` で試す。NB-IoTで試す場合は、当該契約・エリアでIPデータ通信を利用できることを確認して `nb-iot` を指定する。NB-IoTでは撮影画像のサイズや電波状況によって転送期限に達しやすいため、実際のJPEGで所要時間を記録する。

手持ちSIMのキャリア、プラン、APNは未共有。利用可否は実際の契約条件と試験結果で判断する。

## 初回試験

1. [Step 6](06_slack_wifi.md) のSlackアプリを使う。Botに `files:write` を付け、試験チャンネルにBotを招待し、BotトークンとチャンネルIDを用意する。[Slackのファイル共有手順](https://docs.slack.dev/messaging/working-with-files/)
2. USBとバッテリーを外した状態でLTEアンテナを接続し、基板の表示に従ってnano SIMを挿入する。SIMがPIN保護されている場合、この試験を行う間のPINロック設定を元の端末で確認する。ファームウェアは `CPIN: READY` のSIMを使用する。最初は安定したUSB電源で動かす。[LILYGOのボード資料](https://github.com/Xinyuan-LilyGO/LilyGo-T-SIM7080G)
3. [slack_lte.sample.json](../../slack_lte.sample.json) を `slack_lte.json` にコピーし、microSDのルートに置く。次の項目を設定し、実ファイルは手元に保管する。Wi-Fi試験用の `slack_wifi.json` と同じカードに置ける。

   | 項目 | 設定 |
   | --- | --- |
   | `apn` | 契約先が指定するAPN |
   | `rat` | `lte-m` または `nb-iot` |
   | `auth` | 契約先指定に従って `none` または `pap` |
   | `apn_user` / `apn_password` | PAPのときは契約先指定値 |
   | `slack_bot_token` / `slack_channel_id` | 試験チャンネル用の値 |

4. microSDを挿し、基板のUSB-Cを使って60秒試験版を書き込む。書き込み直後にログの先頭を取り逃した場合は、モニター接続後にリセットする。

   ```sh
   PLATFORMIO_CORE_DIR="$PWD/.pio/lte-core" pio run -e outdoor-webcam-lte-sleep-test -t upload
   pio device monitor -b 115200
   ```

5. `Saved /step7-….jpg`、`LTE packet attached`、`LTE PPP connected`、`Slack share confirmed`、`Modem power rails disabled`、`Entering DeepSleep for 60 seconds` の順を確認する。試験場所のWi-Fiを使えない状態でも、Slackに同じファイル名とサイズの画像が表示されることを確認する。タイマーで起床し、別名のJPEGと投稿が作成されることまで確認する。
6. 電源を切ってSIMを外し、SIMなしでもJPEG保存後にDeepSleepに入ることを確認する。SIMを戻してから、無効なAPNで登録・PPPの失敗とJPEG保持を確認する。共有確定時に通信が切れた場合は `Slack share could not be confirmed` を記録し、再送する前にチャンネルを確認する。

| ログ | 切り分け |
| --- | --- |
| `CPIN is not READY` | SIMの挿入方向、接触、PINロックを確認 |
| `LTE registration denied` / `attachment timed out` | 契約のRAT・端末条件、エリア、アンテナ、APNを確認 |
| `PPP address negotiation timed out` | APN、IPv4 PDP、認証、インターネット利用条件を確認 |
| `Time synchronization timed out` | DNSとUDP 123の疎通を確認。有効なRTC時刻がない場合はTLS送信をスキップ |
| SlackのHTTP・APIエラー | HTTPステータス、権限、チャンネル参加、証明書チェーン、JPEGサイズと通信時間を確認 |

## 1NCE SIMでの試験（代替候補）

法人経由でソフトバンクの「1NCE IoTフラットレート」のカード型SIMを調達し、ナノサイズで使う。ソフトバンクの案内では、日本国内の対応方式は4GとLTE-M。SIM7080Gを使う本試験ではLTE-Mを選ぶ。[ソフトバンクの1NCE製品情報](https://www.softbank.jp/business/service/iot/1nce/)

1. 到着後、1NCEポータルでSIMの状態と指定APNを確認する。microSDの `slack_lte.json` に指定APNと `rat: lte-m` を設定する。公式資料はIPv4を指定し、ユーザー名・パスワードは空欄としている。現行版では `auth: none` で初回試験を行う。PPPでPAPを要求された場合は、空の認証情報を扱えるか確認する。[1NCEのAPN設定](https://help.1nce.com/docs/connectivity-services/connectivity-services-data-services/data-services-apn/) · [新規SIMの既定APNに関する案内](https://help.1nce.com/platform-migration/breaking-changes/)
2. NUROモバイルの試験と同じ基板・アンテナ・場所で60秒版を実行し、網登録、PPP接続、Slack投稿のログを確認する。接続できない場合は `CEREG`、`CGATT`、`CSQ` を比較する。投稿成功後はポータルで通信量を確認する。500MBは最大10年間で使う容量なので、60秒版の連続運転は初期確認までとする。[ソフトバンクの1NCE料金・仕様](https://www.softbank.jp/business/service/iot/1nce/)

## SORACOM SIMでの次回試験

入手したSIMがplan-D（D-500MB）であることをコンソールで確認する。以下の手順はドコモ回線のLTE-Mに対応した「SORACOM Air SIMカード plan-D サイズ:ナノ（データ通信のみ/D-500MB）」を想定する。[SORACOMの商品ページ](https://soracom.jp/store/13380/) · [日本カバレッジ](https://soracom.jp/services/air/japan_coverage/)

1. 設置場所のドコモLTE-Mエリアを確認する。SORACOMの国内動作確認済みモジュール一覧ではSIM7080Gの掲載を確認できなかったため、この組み合わせでの接続可否は実機で確認する。[国内の動作確認済みモジュール](https://www.soracom.jp/store/soracom-confirmed-modules/)
2. ユーザーコンソールに登録し、SIMの状態を確認する。電源を切ってnano SIMを交換し、microSD上の設定をplan-Dの公開設定に更新する。`rat` は `lte-m`、`auth` は `pap` を選択し、公式の「アクセスポイント名(APN)の設定」表からAPN・ユーザー名・パスワードを転記する。公式表はPAPとCHAPを案内している。LTEビルドで使うArduinoのSDKはPPP PAPを有効にしている。[SORACOMの公式APN表](https://users.soracom.io/ja-jp/docs/air/apn-settings/)
3. 手持ちSIMと同じ60秒試験を行い、コンソールのセッション・通信量とSlack画像、microSDのJPEG、起床と電源停止ログを照合する。通過後に `outdoor-webcam-lte` を書き込み、バッテリーで翌日の起床と投稿、通信時ピークとDeepSleep時の電流を確認する。

通常版では撮影前にNTPで時刻を確認する。電源投入・リセットが12:00:00〜12:00:59 JSTの範囲外なら起動通知を試み、撮影はタイマー起床まで待つ。通知にはBotの `chat:write` が必要。目標より1分を超えて早く起床した場合は残り時間だけ再度DeepSleepに入る。[Step 7の時刻調整](07_deep_sleep.md)

## 実装と試験環境

| PlatformIO環境 | 経路 | 起床間隔 |
| --- | --- | --- |
| `outdoor-webcam-lte-sleep-test` | SIM7080G / PPP | 固定60秒 |
| `outdoor-webcam-lte` | SIM7080G / PPP | 毎日12:00 JSTを目標に起床。NTP未同期時は固定24時間 |
| `outdoor-webcam-sleep-test` | Wi-Fi | 固定60秒 |
| `outdoor-webcam` | Wi-Fi | 毎日12:00 JSTを目標に起床。NTP未同期時は固定24時間 |

LTE環境はPPPを含むpioarduino 55.03.37（Arduino ESP32 3.3.7）に固定している。LTEのビルド・書き込み時は上記のように `PLATFORMIO_CORE_DIR` を分けると、Wi-Fi環境のArduino 2.xとパッケージキャッシュが競合するのを避けられる。ボード例に従い、UART1はESP32のRX GPIO4、TX GPIO5、PWRKEY GPIO41、DTR GPIO42を使用する。モデム給電のDC3は3.0 V、レベル変換のBLDO1は3.3 V。GNSS給電は停止する。[LILYGOのモデム・DeepSleep例](https://github.com/Xinyuan-LilyGO/LilyGo-T-SIM7080G/tree/master/examples/MinimalModemAndEspSleep) · [SIMComのATコマンド・PPP資料](https://github.com/Xinyuan-LilyGO/LilyGo-T-SIM7080G/tree/master/datasheet)

ESP32のHTTPSクライアントが同梱のISRG Root X1とホスト名で `slack.com` と `files.slack.com` を検証する。リダイレクトは無効。BotトークンはSlack APIの2リクエストで使い、画像の生バイトは発行済みURLへ送る。JPEGは成否にかかわらずmicroSDに保持され、次回起床は新しい画像を撮影する。

LTEは起床ごとに登録を1回試みる。起動応答は約12秒、登録・パケット接続のポーリングは約90秒、PPPのIPアドレス待ちは30秒、NTPは15秒。これらに個別のATコマンドとモード切り替えの待機が加わる。HTTPSはI/Oタイムアウト15秒、各リクエストの送受信ループに90秒の期限を設ける。共有確定前の一時的なエラーに限り、同じ回線で画像送信を最大3回試みる。共有の成否が不明な場合はその場で再試行しない。

終了時はNTPを止め、PPPを閉じてSIM7080Gの通常電源断を試み、DC3とBLDO1を停止する。その後microSDを閉じてESP32をDeepSleepに入れる。モデムごと電源を切る構成のため、PSMで回線を保持する場合の復帰時間と待機電流は計測対象外とする。

## 検証状況

2026年12月5日、PlatformIOでLTE・Wi-Fiの各24時間版と60秒版をビルドし、4環境でファームウェアイメージを生成した。ビルド用PCのOpenSSLでは、同梱のISRG Root X1で `slack.com` と `files.slack.com` の証明書チェーンとホスト名の検証に成功した。

Step 7の固定60秒版は18650バッテリーで起床を確認済み。固定24時間版は翌日の投稿を確認済み。NTPで起床時刻を調整する版の24時間試験と電力測定は保留。

ユーザー実機でNUROモバイルのnano SIMを試験した。SIMホルダーは押して固定し、もう一度押すと戻るタイプで、金属接点をバッテリーボックス側にして挿入した。LTEアンテナは基板表示の `NBIOT` 端子に接続した。

- LTE-M、NB-IoTとも、SIMの準備状態を確認した後、回線登録・パケット接続の待機がタイムアウトした。PPPとSlack送信は未到達。NUROの契約条件、設置地点の電波状況、網の応答のどれが原因かは未確定。
- 両方でJPEGを保存・保持し、モデムが電源断に応答した後、60秒DeepSleepへ移行した。LTE-M試験ではタイマー起床後のUSB再接続と次の撮影も確認した。
- 次回はタイムアウト行の `CEREG`（網登録）、`CGATT`（パケット接続）、`CSQ`（信号品質）を記録する。各項目の `-1` は取得できなかったことを示す。`CEREG=2` は探索中、`1` と `5` は登録済み、`CGATT=0` は未接続、`CSQ=99` は信号品質不明。モデム付近の赤LEDにはモデムの状態表示と回線状態表示がある。[SIMCom ATコマンド資料](https://github.com/Xinyuan-LilyGO/LilyGo-T-SIM7080G/tree/master/datasheet) · [LILYGOのLED資料](https://github.com/Xinyuan-LilyGO/LilyGo-T-SIM7080G#8%EF%B8%8F%E2%83%A3-on-board-led)
- 診断ログ追加後のLTE-M再試験では `CEREG=2, CGATT=0, CSQ=23`。SIMは認識され、信号強度の測定値は取得できたが、タイムアウト時点で登録探索中かつパケット未接続だった。測定値から接続先事業者や契約の対応可否は判定できない。317,017バイトのJPEGを保持し、モデム給電停止後に60秒DeepSleepへ移行した。
- 次回は入手済みのSORACOM SIMで比較試験を行う。実機のPPP・NTP・TLSとSlack投稿成功、24時間周期と電力測定は未検証。
