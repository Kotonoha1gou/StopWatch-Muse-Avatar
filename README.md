# StopWatch で自分のアバターと話す（r10）

M5Stack StopWatch 用の開発版です。Muse で受け取った日本語の返事を字幕で表示し、chibi-tts ベースの「あいろぐ」単独話者モデルで読み上げます。音声合成は端末上で動きます。会話には Wi-Fi、Muse 側の利用設定とペアリングが必要です。

**このフォルダーはビルド用ソースです。** 書き込み用の完成品、音声モデル本体、認証情報、署名鍵、端末の復元データは含みません。この版の実機での起動、音質、応答速度、導入・復元、長時間の連続会話は未検証です。実験専用の環境でお使いください。

![時計のみ、時計とロボット、ロボットのみの3つの画面を描画した例](robot.png)

## 操作

- 待機時は CLOCK、CLOCK + PET、PET の3種類です。時計の数字をタップするか、大きなアバターを約0.5秒長押ししてメニューを開きます。時計は日本時間で、表示切り替えは再起動まで有効です。
- 待機中にアバターを短くタップすると回って喜びます。軽く左右に2往復すると驚きます。会話を終えた時に自動では回りません。揺れに対する反応は選んだコマによって変わります。
- 計測画面を出て青ボタンを押しながら話し、離すと送信します。TIMER 内では青が開始・停止、黄色がラップです。停止中に黄色を1秒長押しするとリセットします。
- BADGE は画像と QR の切り替え、IMU は傾きの表示です。名札の標準例はロボットと https://example.org/ です。スリープ時間は端末の Display で調整できます。

## 絵を選ぶ

標準のアバターは図形で描いたロボットです。Muse Gadget SDK 付属の Jolly アバターは、SDK のライセンス（Apache License）の対象外で再配布できないため、この配布物では使っていません。

標準のロボットを使うときは `unset STOPWATCH_ART_DIR` を実行します。絵を入れ替える場合は、先に [CUSTOMIZE.md](CUSTOMIZE.md) の手順で外部フォルダーにヘッダー2個を生成し、ビルド前にそのフォルダーを指定します。

```sh
export STOPWATCH_ART_DIR="$HOME/stopwatch-private/build1"
```

アバターはビルド時に1体選びます。PNG 1枚で簡単な動きを付けられます。自作の表情や口の形を使うときは、必要なコマだけ個別 PNG を指定できます。全41コマの名前は `python3 tools/customize.py --list-frames` で確認できます。生成物は個人の画像や URL を含むので、このフォルダーの外に置いてください。ヘッダーはコンパイルされるコードです。自分で生成した物を使ってください。

## Muse への適用とビルド

ESP32-S3、フラッシュ 16 MiB、PSRAM 8 MiB の StopWatch が対象です。ESP-IDF 6.0.3 を有効にし、この README のある場所から実行します。SDK は未変更の作業用コピーを使ってください。利用するサービスの認証や開発者設定はご自身の [Muse Gadget SDK](https://github.com/meta/muse-gadget-sdk/tree/c1e974ef97db2d02ddf1810409487cc4a4380bd6) の説明を確認してください。初期設定の SDK トークンは空です。

```bash
SDK="$HOME/muse-stopwatch-dev"
git clone https://github.com/meta/muse-gadget-sdk.git "$SDK"
git -C "$SDK" checkout --detach c1e974ef97db2d02ddf1810409487cc4a4380bd6
bash source/build.sh "$SDK/esp32"
```

対象ファイルの SHA-256 を検査し、差分を適用して、SDK の esp32/build-koto にアプリと区画表を生成します。差分を適用済みの SDK には再適用できません。絵やソースを変えたら新しい作業用コピーで試してください。ビルド時の版は `1.0.0+gc1e974ef.robot10` です。検証環境では依存コンポーネントをローカルに用意し、SDK の CMake にその依存関係を明記してビルドしました。新規環境でのオンライン解決は未検証です。

## 音声モデルの準備

[あいろぐの単独話者モデルと蒸留デコーダー](https://huggingface.co/AILogDev/chibi-tts-ailog/tree/c40de7f23ed963e0195401d69d13c51a4cd90839) を [chibi-tts-esp32](https://github.com/Corvelis/chibi-tts-esp32/tree/93ee60c) で動かします。音声合成は Distill、読み・アクセント推定は [chibi-yomi](https://huggingface.co/simulacra-inc/chibi-yomi/tree/d76d99c3c193db5bdd3086cb1723e80fb70749fd) の通常モードです。r9 から話者と再生処理を維持し、読み候補の絞り込みを解除しました。

例えば「焦らなくて大丈夫だよ。」の冒頭は、開発用 Mac で「アセラナクテ」と推定されます。単語を指定した読み替えは加えていません。固有名詞などには誤読が残り得ます。

開発用 PC で次の3ファイルを作ります。音声用の2ファイルは合計約2.25 MB、読みモデルと英単語辞書は約6.82 MB です。元のモデルやブラウザ用のデータをそのまま本体に書き込むことはできません。

Python 3.12 と NumPy 2.3.5 でオフライン変換を検証しました。`--download` は [入力ファイル一覧](tests/models.json) の4件を Hugging Face から取得します。[出典と利用条件](licenses/StopWatch-changes.md) を先に確認してください。出力先は新しいフォルダーを指定します。

```bash
UP="$HOME/chibi-tts-stopwatch-r10"
OUT="$HOME/stopwatch-r10-models"
git clone https://github.com/Corvelis/chibi-tts-esp32.git "$UP"
git -C "$UP" checkout --detach 93ee60c
python3.12 -m venv "$HOME/stopwatch-r10-env"
PY="$HOME/stopwatch-r10-env/bin/python"
"$PY" -m pip install numpy==2.3.5
"$PY" tools/prepare_ailog.py --upstream "$UP" --download --out "$OUT"
"$PY" tools/check_models.py "$OUT"
```

オフラインで変換する場合は、あいろぐ版の `model.safetensors` と `ailog-distill.bin`、chibi-yomi の `yomi.gguf`、`words.tsv` の名前で同じフォルダーに入れ、`--download` を `--input "$HOME/stopwatch-inputs"` に置き換えます。変換スクリプトと入出力の SHA-256、モデルの配置と位相のヘッダーを検査します。読みモデルはこの移植用の圧縮形式を使用するため、上流の s3 用ヘッダーに差し替えないでください。`--out` はソースの外に作る新規フォルダーです。この手順では実機に書き込みません。

| ファイル | フラッシュ上の開始位置 | 用途 |
|---|---|---|
| partition-table.bin | 0x010000 | 専用区画表 |
| muse-gadget.bin | 0x020000 | 単一アプリ、上限 0x480000 バイト |
| weights.bin | 0x4A0000 | 量子化した音声モデルの使用部分、1,873,280 バイト |
| decoder.bin | 0x670000 | 蒸留デコーダーと音高補正、375,104 バイト |
| yomi.bin | 0x830000 | 読みモデルと辞書、6,822,264 バイト |

**この表だけで書き込まないでください。** 元の OTA 予備領域、apps、files 等の配置が変わります。誤った組み合わせや電源断で本体が起動できなくなる可能性があります。通常の `idf.py flash` では上記のモデル3点は入りません。ほかの版の区画表やモデルと混ぜないでください。端末固有の設定と全領域のバックアップ、ブートローダーと保護設定の照合、同じ個体への復元方法の検証が必要です。このソースには、他の端末への導入・復元手順は含めていません。

## USB 名札

BadgeEditor.html をローカルで開くと表示用の画像や QR を作れます。配布用の絵には反映されません。badge_usb.py は robot10 で動作中の本体専用で、macOS と pyserial を使用します。対象の USB 機器を1台だけ接続すると、接続先を自動判定します。診断を終了し、最初の会話と音声初期化を終えてから使います。次は1番目の一時枠を使う例です。

```bash
python3 badge_usb.py status
python3 badge_usb.py put 1 "$HOME/Downloads/badge-1.bin"
python3 badge_usb.py clear 1
```

一時枠は3個あり、再起動時に消えます。画面を見ながら実際の QR の読み取り先を確認してください。

## 手元での検証

[画像変換用の環境](CUSTOMIZE.md)、Node.js、Clang と Clang++ を使います。モデルの検査には上記の `OUT`、操作試験には差分適用後の `SDK` が必要です。実機や USB ポートは使用しません。

```bash
python3 -B tests/test_customize.py
python3 -B tests/test_r10.py "$OUT"
python3 -B tests/test_fit9.py
python3 -B tests/test_voiced9.py
python3 -B tests/test_badge_usb.py
node tests/test_badge_editor.cjs
BOARD="$SDK/esp32/components/muse/boards/board_m5stack_stopwatch.c"
python3 -B tests/test_buttons6.py "$BOARD"
python3 -B tests/test_timer_panel.py "$BOARD"
python3 -B tests/test_shake6.py "$BOARD"
```

## 由来と改変点

StopWatch のフラッシュ上に音声モデルの必要部分と圧縮した読みモデルを配置し、必要な行列を部分的に展開します。音声の各区間は最大224フレームです。わずかな長さ超過では音素を残したまま長さを調整し、長文は分割して処理します。音声合成の一時領域を共有し、2コアの再生データ生成の進捗は内部 RAM で管理します。

[出典と変更一覧](licenses/StopWatch-changes.md) に利用したプロジェクトとライセンスの参照先をまとめました。メーカー公式版ではありません。
