# おせっかいさん

悩みや孤独を抱える人が、かわいいキャラクターに声で話しかけられる相談ロボットの試作です。
全国情報教育コンテスト応募作品。

## できること
- M5Stack Core2の「話す」ボタンで録音（最長8秒）
- Macへ送って、Whisperで文字にする
- 言葉を見て「雑談／相談／あぶない言葉」に分け、返事を出す
- あぶない言葉のときは、相談窓口（よりそいホットライン）を案内
- Macのアプリで、履歴と録音を見返す

※ いまの返事は、言葉の一覧で分けて決めたセリフです。AIによる返事は今後の予定です。

## 構成
- `m5_sketch/` ... M5Stack Core2のプログラム（Arduino IDE）
- `mac_server/` ... Mac用のサーバー（Python）とアプリ画面（HTML）

## 動かし方
1. `m5_sketch/m5_sketch.ino` の `WIFI_SSID` `WIFI_PASS` `MAC_HOST`（MacのIP）を自分の環境に書き換えて、M5Stack Core2に書き込む（ライブラリ: M5Unified）
2. Macで次を実行
   ```
   cd mac_server
   python3 -m venv venv && source venv/bin/activate
   pip install -r requirements.txt
   python3 osekkai_server.py
   ```
3. M5の左ボタン → 「話す」を押して話しかける。Macのブラウザで http://localhost:5055/ を開くと履歴が見られる

## プライバシー
録音と記録は、実行したMacの `data` フォルダにだけ保存されます（このリポジトリには含みません）。

## 使ったもの・出典
Whisper / faster-whisper、M5Unified、Flask。相談窓口の電話番号は各窓口の公式情報です。
開発の一部で、AI（Claude）にプログラム作成を手伝ってもらいました。
