/* Invoked after C2MIR generates MIR, while source positions still exist. */
extern void genesis_definition(MIR_item_t, const char *, unsigned, unsigned, unsigned, unsigned);
for (node_t n = NL_HEAD(NL_HEAD(r->u.ops)->u.ops); n; n = NL_NEXT(n)) {
  if (n->code != N_FUNC_DEF || !n->attr) continue;
  node_t d = NL_EL(n->u.ops, 1);
  node_t id = NL_HEAD(d->u.ops);
  node_t spec = NL_HEAD(NL_HEAD(n->u.ops)->u.ops);
  decl_t decl = n->attr;
  if (!id || !spec || id->code != N_ID || !decl->u.item) continue;
  pos_t pos = POS(id), start = POS(spec);
  if (!pos.fname) continue;
  // MIR lowers both integers and pointers to integer registers. Check the
  // pointed-to type here, before the C declarations are discarded.
  int init = !strcmp(id->u.s.s, "init");
  if (init || !strcmp(id->u.s.s, "frame")) {
    const char *expected[] = {init ? "Genesis" : "GenesisFrame", "DatafriendDatabase"};
    struct func_type *fn = decl->decl_spec.type->u.func_type;
    node_t arg = fn->param_list ? NL_HEAD(fn->param_list->u.ops) : NULL;
    for (unsigned i = 0; i < (init ? 2u : 1u); ++i) {
      struct type *type = arg && arg->code == N_SPEC_DECL ? get_param_decl_spec(arg)->type : NULL;
      struct type *target = type && type->mode == TM_PTR ? type->u.ptr_type : NULL;
      node_t tag = target && target->mode == TM_STRUCT ? NL_HEAD(target->u.tag_type->u.ops) : NULL;
      if (!tag || tag->code != N_ID || strcmp(tag->u.s.s, expected[i])) {
        error(c2m_ctx, pos, "%s argument %u must point to %s", id->u.s.s, i + 1, expected[i]);
        break;
      }
      arg = NL_NEXT(arg);
    }
  }
  if (!start.fname || strcmp(start.fname, pos.fname)) start.lno = 0;
  genesis_definition(decl->u.item, pos.fname, pos.lno, pos.ln_pos, start.lno, start.ln_pos);
}
