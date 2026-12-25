# StopWatch 向けの変更と出典

本フォルダーは、M5Stack StopWatch 用の非公式な開発用ソースです。

- [Muse Gadget SDK](https://github.com/meta/muse-gadget-sdk/tree/c1e974ef97db2d02ddf1810409487cc4a4380bd6) の StopWatch 用の会話、字幕、オーディオ、ディスプレイ、ボタン、IMU、名札、メモリ設定を変更しています。SDK の許諾条件は [Muse-Apache-2.0.txt](Muse-Apache-2.0.txt) と [SDK の説明](https://github.com/meta/muse-gadget-sdk/blob/c1e974ef97db2d02ddf1810409487cc4a4380bd6/README.md#license) を参照してください。Jollybot はこの Apache 2.0 の対象外です。標準の星のアンテナのロボットは `tools/robot.py` で作成した独自素材です。
- [chibi-tts-esp32](https://github.com/Corvelis/chibi-tts-esp32/tree/93ee60c) の音声合成コードを使用し、ESP32-S3 上でのフラッシュの直接参照、行列の部分展開、一時メモリの共有、2コアの処理、発話の分割、端末の再生処理との接続を変更しています。上流の音声合成コードの [LICENSE](../source/chibi_tts/LICENSE) と [NOTICE](../source/chibi_tts/NOTICE) を保持しています。NOTICE は上流プロジェクト全体の原文です。上流の別話者やキャラクター、学習データ、デモの音声デコーダーは同梱していません。
- [AILogDev/chibi-tts-ailog](https://huggingface.co/AILogDev/chibi-tts-ailog/tree/c40de7f23ed963e0195401d69d13c51a4cd90839) は、chibi-tts をもとにした非公式の単独話者モデルです。[LICENSE](ailog-LICENSE)、[NOTICE](ailog-NOTICE)、[モデルカード](ailog-model-card.md) を原文のまま収録しています。モデルカード内のファイル名は配布元を基準にしています。学習元や設定は上流の [config.json](https://huggingface.co/AILogDev/chibi-tts-ailog/blob/c40de7f23ed963e0195401d69d13c51a4cd90839/config.json) に記載されています。
- `tools/prepare_ailog.py` は上流の変換処理を呼び、デモ用素材の工程を省きます。音声の重みを量子化して展開し、蒸留経路で必要な先頭部分だけを `tools/trim.py` で残します。蒸留デコーダーは変更せずに使います。学習済みモデルの本体は配布用ソースに含めません。
- 読みモデルと英単語辞書は [simulacra-inc/chibi-yomi](https://huggingface.co/simulacra-inc/chibi-yomi/tree/d76d99c3c193db5bdd3086cb1723e80fb70749fd) です。StopWatch 向けの圧縮形式で格納し、r10 では通常の読み推定を使います。個別の単語の補正は加えていません。
- 名札エディターに組み込まれている QR エンコーダーの出典・改変点・ライセンスは [BadgeEditor.html](../BadgeEditor.html) に記載しています。フォント、画像、組み込みライブラリにはそれぞれの許諾条件があります。バイナリを配布する際は、利用するモデルの条件と、実際に組み込む素材・依存関係の表記も確認してください。
