/* 非官方的 Linux 移植，與上游無關。
 * 第 4.1 步的驗證：不經 Fcitx5，直接連結 libcore.a，照外掛的載入順序建好引擎，打 su3cl3 再按 Enter，印出送出的字。
 * 用法：smoke <share/fcitx5-shanjie 目錄> [按鍵…]   沒給按鍵時打 su3cl3 + Enter。 */
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "shanjie.h"

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static int snap(int32_t rc, ShanjieOutput *o) { shanjie_output_free(o); return rc; }

int main(int argc, char **argv) {
  if (argc < 2) { fprintf(stderr, "usage: smoke <datadir> [keys]\n"); return 2; }
  char lex[1024], packs[1024], lm[1024], tiny[1024], coll[1024];
  snprintf(lex, sizeof lex, "%s/lexicon", argv[1]);
  snprintf(packs, sizeof packs, "%s/packs", argv[1]);
  snprintf(lm, sizeof lm, "%s/lm/bigram.sjlm", argv[1]);
  snprintf(tiny, sizeof tiny, "%s/lm/tinylm.sjtl", argv[1]);
  snprintf(coll, sizeof coll, "%s/lm/colloquial.sjlm", argv[1]);

  double t0 = now();
  ShanjieEngine *e = NULL;
  int rc = shanjie_engine_new_packs(lex, 0, packs, 29, &e);
  if (rc) { printf("new_packs rc=%d\n", rc); return 1; }
  if ((rc = shanjie_engine_load_lm(e, lm))) { printf("load_lm rc=%d\n", rc); return 1; }
  if ((rc = shanjie_engine_load_tinylm(e, tiny))) { printf("load_tinylm rc=%d\n", rc); return 1; }
  if ((rc = shanjie_engine_load_colloquial(e, coll))) { printf("load_colloquial rc=%d\n", rc); return 1; }
  ShanjieOutput *o = NULL;
  if ((rc = snap(shanjie_engine_set_key_scheme(e, 1, &o), o))) { printf("set_key_scheme rc=%d\n", rc); return 1; }
  printf("load %.2fs\n", now() - t0);

  const char *keys = argc > 2 ? argv[2] : "su3cl3\n";
  for (const char *p = keys; *p; p++) {
    ShanjieKey k = {1, (uint32_t)(unsigned char)*p, 0};
    if (*p == '\n') k.kind = 3, k.ch = 0;
    else if (*p == ' ') k.kind = 2, k.ch = 0;
    o = NULL;
    rc = shanjie_engine_key(e, k, &o);
    if (rc) { printf("key rc=%d\n", rc); return 1; }
    printf("key %-2s handled=%d preedit=[%s] commit=[%s] cands=%u sel=%d\n",
           *p == '\n' ? "\\n" : (char[]){*p, 0}, o->handled, o->preedit, o->commit, o->candidate_count, o->candidate_selected);
    shanjie_output_free(o);
  }
  shanjie_engine_free(e);
  return 0;
}
