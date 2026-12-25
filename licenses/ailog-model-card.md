---
language:
- ja
license: apache-2.0
base_model: simulacra-inc/chibi-tts
tags:
- text-to-speech
- distillation
- esp32
---
# あいろぐ

ailog による日本語の単独話者モデルと端末用の蒸留デコーダーです。独自の合成音声を参照し、Aratako さんの [Irodori-TTS v5-Small-MF](https://huggingface.co/Aratako/Irodori-TTS-v5-Small-MF) で生成した教師音声を使って、逆瀬川さんの [chibi-tts](https://huggingface.co/simulacra-inc/chibi-tts) を追加学習しました。参照音声、教師音声、第三者の教師モデルは同梱しません。

## 使い方

- model.safetensors と config.json が話者モデルです。話者名は「あいろぐ」、設定用 ID は ailog、出力は24 kHz モノラルです。phase.json は選択した位相雑音の条件です。
- ailog-distill.bin は組み込み実装向けの追加モデルです。主デコーダー328,512バイトと音高補正器46,592バイトを順に格納し、ノイズゲインを +1.25 dB 補正済みです。別の話者との組み合わせやデバイスへの直接書き込みには対応しません。

[chibi-tts for ESP32](https://github.com/Corvelis/chibi-tts-esp32) の [PC の準備](https://github.com/Corvelis/chibi-tts-esp32/blob/main/docs/setup.md) を済ませ、リポジトリのルートで実行します。必要なファイルは自動取得・照合され、`models/ailog` に保存されます。

```sh
python tools/prepare.py --voice ailog
bash tools/test-host.sh
```

日本語14文の読み推定と合成を含む蒸留の RTF は CoreP4X で 0.097、CoreS3 で 0.498 です。

## 学習と評価

公式コーパスの文を使いました。最終の話者適応は1,500文で実施し、教師の音響特徴と自己予測時の話者特徴を合わせました。蒸留では組み込み版 Full の5,128件から音素ごとに最大7点ずつ音高やフィルタ係数を取り出し、小型デコーダーを学習しました。挨拶640件を音高補正に追加しています。

基本モデルの検査では同じ文を読む教師合成音声との CAM++ 平均コサイン類似度が19文の評価セットで0.8929、別の30文で0.8910でした。元の参照音声との比較はそれぞれ0.7924、0.7883です。音素を固定した基本モデルの結果で、蒸留版や実機のスピーカー出力の評価は含みません。学習にも使った特徴量であり、人が採点した自然さとは異なります。固有名詞の読み、疑問文や高域の再現には差が出ます。

## 出典と利用

[config.json](config.json) と [NOTICE](NOTICE) に由来と変更点があります。ailog は、あいろぐの基本モデルと蒸留デコーダー、およびこのパッケージの独自設定を [Apache License 2.0](LICENSE) で提供します。商用利用、改変、再配布が可能です。再配布時にはライセンス本文を添え、適用される帰属・NOTICE を維持し、変更したファイルには変更を明記してください。詳細はライセンス本文をご覧ください。

この指定はモデルと設定の配布条件です。教師に使用した Irodori-TTS の重み、参照音声、キャラクター画像は含みません。生成した音声に一律のライセンスを指定するものでもありません。[Irodori-TTS のモデルカード](https://huggingface.co/Aratako/Irodori-TTS-v5-Small-MF#-license--ethical-restrictions) にある、本人の同意を得ない声の模倣や誤解を招く用途に関する注意も参照してください。
