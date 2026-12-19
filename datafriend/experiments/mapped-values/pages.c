/* Build in the same translation unit as the pinned AELMDB fork. No vendor edits. */
#include "mdb.c"
#include <sys/mman.h>

void *lab_base(MDB_env *env) { return env->me_map; }

#ifdef MAPPED
/* Only Datafriend fact edits call this. In those transactions 12-byte keys
 * identify namespace facts. The only metadata write is a 5-byte counter key.
 * Capture final live leaves before commit frees the dirty list. Never publish
 * a dirty buffer address. The host is the only writer and never resizes. */
extern void lab_move(void *, const unsigned char *, unsigned char *, size_t);
extern size_t lab_pages;
int lab_commit(MDB_txn *tx, void *ctx) {
  MDB_env *env = tx->mt_env;
  if (tx->mt_parent || (tx->mt_flags & MDB_TXN_SPILLS) || (env->me_flags & MDB_WRITEMAP)) {
    mdb_txn_abort(tx);
    return MDB_INCOMPATIBLE;
  }
  MDB_ID2L dl = tx->mt_u.dirty_list;
  size_t count = dl[0].mid, n = 0;
  pgno_t small[64], *pages = count > 64 ? malloc(count * sizeof(*pages)) : small;
  if (!pages) {
    mdb_txn_abort(tx);
    return ENOMEM;
  }
  for (size_t i = 1; i <= count; ++i) {
    MDB_page *p = dl[i].mptr;
    if (IS_LEAF(p) && !(MP_FLAGS(p) & (P_LOOSE | P_SUBP | P_LEAF2)) && NUMKEYS(p) &&
        NODEKSZ(NODEPTR(p, 0)) == 12)
      pages[n++] = p->mp_pgno;
  }
  int rc = mdb_txn_commit(tx);
  if (!rc) {
    lab_pages += n;
    for (size_t i = 0; i < n; ++i) {
      MDB_page *p = (MDB_page *)(env->me_map + pages[i] * env->me_psize);
      if (!IS_LEAF(p) || p->mp_pgno != pages[i])
        abort();
      for (unsigned j = 0; j < NUMKEYS(p); ++j) {
        MDB_node *node = NODEPTR(p, j);
        if (NODEKSZ(node) != 12 || NODEDSZ(node) < 8)
          abort();
        unsigned char *v = (unsigned char *)NODEDATA(node);
        if (node->mn_flags & F_BIGDATA) {
          pgno_t pg;
          memcpy(&pg, v, sizeof(pg));
          v = (unsigned char *)env->me_map + pg * env->me_psize + PAGEHDRSZ;
        }
        lab_move(ctx, (const unsigned char *)NODEKEY(p, node), v + 8, NODEDSZ(node) - 8);
      }
    }
  }
  if (pages != small)
    free(pages);
  return rc;
}
#endif
