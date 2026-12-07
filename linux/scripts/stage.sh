#!/bin/bash
# 非官方的 Linux 移植，與上游無關。
#
# 編核心（libcore.a）與評測 CLI，整理執行期資料目錄：
#   linux/build/target/                     cargo 的輸出（跟 repo 根目錄的 target/ 分開）
#   linux/build/stage/lib/libcore.a
#   linux/build/stage/include/shanjie.h
#   linux/build/stage/share/fcitx5-shanjie/{lexicon,packs,lm,LICENSES}
# 資料目錄的排法跟上游 Windows 版一樣（data/lexicon、data/packs、data/lm，windows/host/src/engine.rs 的 load_with_settings）。
# 檔案清單照上游 macOS App（scripts/build-app.sh 的 Resources 那一段），五個詞包加上醫療詞包都帶。
#
# 需要：PATH 上有 cargo；data/lm/ 已經用 scripts/fetch-models.sh 下載並驗過。
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT"
fail() { echo "stage.sh: $*" >&2; exit 1; }

export CARGO_TARGET_DIR="$ROOT/linux/build/target"
STAGE="$ROOT/linux/build/stage"
SHARE="$STAGE/share/fcitx5-shanjie"

for f in bigram.sjlm classes.sjc kn.sjkn tinylm.sjtl trigram.sjt3 trigram-chat.sjt3 colloquial.sjlm colloquial-attribution.tsv; do
  [ -s "data/lm/$f" ] || fail "data/lm/$f 不存在；先跑 scripts/fetch-models.sh"
done
sha256sum -c --quiet data/bigram.sjlm.sha256 data/classes.sjc.sha256 data/kn.sjkn.sha256 data/tinylm.sjtl.sha256 \
  data/trigram.sjt3.sha256 data/trigram-chat.sjt3.sha256 data/colloquial.sjlm.sha256 data/colloquial-attribution.tsv.sha256 \
  || fail "data/lm/ 的檔案跟 data/*.sha256 對不上"

cargo build --release --locked -p core
cargo build --release --locked -p cli --bin shanjie-eval

rm -rf "$STAGE"
mkdir -p "$STAGE/lib" "$STAGE/include" "$SHARE/lexicon" "$SHARE/packs" "$SHARE/lm" "$SHARE/LICENSES"
cp "$CARGO_TARGET_DIR/release/libcore.a" "$STAGE/lib/"
cp core/include/shanjie.h "$STAGE/include/"

L="$SHARE/lexicon"
cp data/lexicon/mcbpmf-data.txt data/lexicon/overlay-add.tsv data/lexicon/sandhi-add.tsv data/lexicon/names-add.tsv \
   data/lexicon/demote.tsv data/lexicon/variant-order.tsv data/lexicon/std-exempt.tsv data/lexicon/rerank-protect.tsv \
   data/lexicon/digits.tsv data/lexicon/mixed-words.tsv data/lexicon/word-boost.tsv data/lexicon/english.tsv "$L/"
# 預先編好的常開詞庫與預測索引（docs/spec/lexicon-binary.md §7、docs/spec/prediction-index-binary.md §5），做法同 build-app.sh。
"$CARGO_TARGET_DIR/release/shanjie-eval" lexbin build --lexicon "$L" --out "$L/lexicon-core.sjlx"
"$CARGO_TARGET_DIR/release/shanjie-eval" predidx build --lexicon "$L" --lm data/lm/bigram.sjlm --out "$L/predidx-core.sjpi"

P="$SHARE/packs"
cp data/packs/acg-add.tsv data/packs/acg-sources.tsv data/packs/acg.json \
   data/packs/quotes-add.tsv data/packs/quotes.json \
   data/packs/it-add.tsv data/packs/it-sources.tsv data/packs/it.json \
   data/packs/beauty-add.tsv data/packs/beauty-sources.tsv data/packs/beauty.json \
   data/packs/meme-add.tsv data/packs/meme-sources.tsv data/packs/meme.json \
   data/packs/medical-add.tsv data/packs/medical-boost.tsv data/packs/medical-sources.tsv data/packs/medical.json "$P/"

cp data/lm/bigram.sjlm data/lm/classes.sjc data/lm/kn.sjkn data/lm/tinylm.sjtl data/lm/trigram.sjt3 \
   data/lm/trigram-chat.sjt3 data/lm/colloquial.sjlm "$SHARE/lm/"

cp LICENSE "$SHARE/LICENSES/LICENSE"
cp LICENSES/McBopomofo-MIT.txt LICENSES/data.md LICENSES/name-suggestion-index-BSD-3-Clause.txt \
   LICENSES/MOE-dict-revised-terms.txt LICENSES/MOE-dict-concised-terms.txt "$SHARE/LICENSES/"
cp data/lm/colloquial-attribution.tsv "$SHARE/LICENSES/"

echo "stage: $STAGE"
du -sh "$STAGE/lib/libcore.a" "$SHARE"
