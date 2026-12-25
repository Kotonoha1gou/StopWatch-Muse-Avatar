# 自分のアバターと名札を作る

RGB または RGBA の静止画 PNG を1枚用意すると、待機・会話・タップなどに使う41コマを作れます。全身を見せたい場合は、背景を透明にして、人物やキャラクターの周りの余白を小さくしてください。画像を指定しなければ、星のアンテナが付いたロボットが表示されます。

## ビルドする絵を選ぶ

- 標準のロボットで試すときは `unset STOPWATCH_ART_DIR` を実行し、[README の手順](README.md) でビルドします。標準の絵は同梱しているので、以下の Python の画像変換は不要です。
- 自分の絵を使うときは以下の手順で2個のヘッダーを生成し、`STOPWATCH_ART_DIR` にそのフォルダーを指定してからビルドします。1回のビルドに入るアバターは1体です。変更時は新しい SDK 作業用コピーで再ビルドします。
- 標準のロボットは `tools/robot.py` で描いています。[Muse Gadget SDK の説明](https://github.com/meta/muse-gadget-sdk/blob/c1e974ef97db2d02ddf1810409487cc4a4380bd6/README.md#license) では Jollybot が Apache 2.0 の対象から除かれているため、同キャラクターの画像と描画コードはこの配布用ソースに含めていません。

## 準備とお試し

Python 3.10 以降を使い、リポジトリのルートで実行します。以下は macOS / Linux の例です。

```sh
python3 -m venv "$HOME/stopwatch-venv"
source "$HOME/stopwatch-venv/bin/activate"
python -m pip install -r tools/requirements.txt
python tools/customize.py --out "$HOME/stopwatch-example"
```

`--out` は新しく作るフォルダーです。親フォルダーは事前に用意してください。既存の出力を上書きしないため、作り直すときは新しいフォルダー名に変えます。画像の変換とQRの生成はすべて手元で行い、URLにもアクセスしません。

## 自分の画像を使う

```sh
python tools/customize.py \
  --avatar "$HOME/stopwatch-private/avatar.png" \
  --out "$HOME/stopwatch-private/build1"
export STOPWATCH_ART_DIR="$HOME/stopwatch-private/build1"
```

- `sakuramochi_sprites.h` に64×64画素の41コマを出力します。縦横比を保ち、各コマを最大112色の RGB565 と透明色に変換します。半透明の境界は縮小後のアルファ値が128以上なら表示します。
- 1枚の絵から、待機中は上下にゆっくり動き、話すときは口の形を切り替えるタイミングで小さく弾み、タップすると回転して喜ぶコマを作ります。自動でハートを足すのは HAPPY の3コマだけです。顔の位置を推定して描き換える処理はありません。`CUSTOM_PORTRAIT` が1になり、びっくりしたときも全身の絵を使えます。
- `badge_data.h` に256×256画素の名札画像と45×45マスのQRを出力します。名札画像の既定値はアバター、URLの既定値は `https://example.org/` です。

生成した2つのヘッダーを手元のビルドで使い、ファームウェアを再ビルドしてください。このツールは本体への書き込みを行いません。

## 個別の表情、写真、URLを指定する

```sh
python tools/customize.py --list-frames
python tools/customize.py \
  --avatar "$HOME/stopwatch-private/avatar.png" \
  --frames "$HOME/stopwatch-private/poses" \
  --badge "$HOME/stopwatch-private/photo.jpg" \
  --url 'https://example.org/hello' \
  --out "$HOME/stopwatch-private/build2"
export STOPWATCH_ART_DIR="$HOME/stopwatch-private/build2"
```

追加オプションはそれぞれ単独でも使えます。

- `--frames` には専用フォルダーを指定します。`--list-frames` に出る `idle_f0.png`、`blink_closed.png`、`speak_a_f0.png` などと同じ名前で、1〜41枚の RGB / RGBA PNG を入れます。個別コマは中央に収めるだけで、回転やハートは加えません。余白やハートも含めて64×64画素で描くと位置を合わせやすくなります。指定のないコマは `--avatar` の静止画から自動生成します。`--avatar` がない場合はロボットのコマで補います。
- `--badge` は PNG / JPEG / WebP の静止画です。縦横比を保って丸い枠に収めます。省略時は個別コマの指定に関係なく `--avatar` の画像を使い、こちらも省略した場合はロボットを使います。
- `--url` は UTF-8 で106バイト以内の公開用 HTTP / HTTPS アドレスです。QRはバージョン5で周囲4マスを白く残し、84バイトまで誤り訂正レベルM、85〜106バイトはLを使います。実際の画面で読み取り先を確認してください。

## 公開前の確認

自作の素材か、加工や利用について許諾のある画像を使ってください。配布する場合は再配布の権利や表示条件、写っている方の同意も確認してください。

元画像、個別コマ、生成ヘッダー、ビルドしたバイナリは公開リポジトリの外で管理してください。画像のメタデータは引き継ぎませんが、画素やQRはファームウェアから取り出せます。URLはコマンド履歴にも残るため、トークンや非公開のリンクは使わないでください。生成先には誤登録を防ぐための `.gitignore` も作ります。別の場所にコピーすると保護が及ばないので、公開前に `git status --short` と `git diff --cached --name-only` を確認してください。

## テスト

```sh
python -B tests/test_customize.py -v
```

合成画像だけで検証します。Cコンパイラ `cc` があれば、両ヘッダーを読み込む小さなプログラムもコンパイルして実行します。
