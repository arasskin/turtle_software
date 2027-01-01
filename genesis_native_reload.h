// Function-span checks adapted from Genesis Studio compiler/reload.inc.
static const char *genesis_program_name(MIR_context_t ctx, MIR_item_t item) {
  switch (item->item_type) {
    case MIR_func_item:
    case MIR_bss_item:
    case MIR_data_item:
    case MIR_ref_data_item:
    case MIR_expr_data_item:
    case MIR_lref_data_item: {
      const char *name = MIR_item_name(ctx, item);
      // Anonymous continuation records and generated literals are image-local.
      return name && strncmp(name, ".lc", 3) ? name : NULL;
    }
    default:
      return NULL;
  }
}

typedef struct {
  const char *start, *end;
  bool restricted;
} GenesisCodeBody;

static const char *genesis_source_position(const char *source, unsigned line, unsigned column) {
  if (!line || !column) return NULL;
  const char *p = source;
  while (--line) {
    p = strchr(p, '\n');
    if (!p) return NULL;
    ++p;
  }
  return strcspn(p, "\n") >= column ? p + column - 1 : NULL;
}

// C2MIR has already parsed the definition. Require a literal identifier at
// its reported position and reject ambiguous edits involving preprocessing.
static GenesisCodeBody genesis_code_body(const char *source, GenesisDefinition *d) {
  const char *p = genesis_source_position(source, d->line, d->column);
  if (!p || strncmp(p, d->name, strlen(d->name))) return (GenesisCodeBody){0};
  GenesisCodeBody b = {0};
  unsigned depth = 0;
  for (; *p; ++p) {
    if (*p == '"' || *p == '\'') {
      char quote = *p++;
      while (*p && *p != quote) {
        if (*p == '\\' && p[1]) ++p;
        ++p;
      }
      if (!*p) break;
    } else if (!strncmp(p, "//", 2)) {
      p = strchr(p, '\n');
      if (!p) break;
    } else if (!strncmp(p, "/*", 2)) {
      p = strstr(p + 2, "*/");
      if (!p) break;
      ++p;
    } else if (*p == '{') {
      if (!depth++) b.start = p;
    } else if (*p == '}') {
      if (!depth) break;
      if (!--depth) {
        b.end = p + 1;
        return b;
      }
    } else if (*p == '#' || *p == '\\' || !strncmp(p, "static", 6)) {
      if (depth) b.restricted = true;
    }
  }
  return (GenesisCodeBody){0};
}
static bool genesis_same_span(const char *a, const char *endA, const char *b, const char *endB) {
  return endA >= a && endB >= b && endA - a == endB - b && !memcmp(a, b, endA - a);
}

// Compare the untouched text before an insertion, then skip exactly the
// definition identified by the compiler. Allow spacing and a preceding
// comment around the new helper, never unrelated declarations or directives.
static bool genesis_skip_definition(const char **left, const char **right, const char *source,
                            GenesisDefinition *d, GenesisCodeBody body) {
  const char *start = genesis_source_position(source, d->start_line, d->start_column);
  const char *name = genesis_source_position(source, d->line, d->column);
  if (!start || !name || start < *right || start >= name || body.restricted) return false;
  for (const char *p = start; p < body.start; ++p)
    if (strchr("#;{}\\", *p)) return false;
  const char *a = *left, *b = *right;
  while (b < start && *a == *b) {
    ++a;
    ++b;
  }
  while (b < start) {
    if (strchr(" \t\r\n", *b))
      ++b;
    else if (!strncmp(b, "//", 2)) {
      b = strchr(b, '\n');
      if (!b) return false;
    } else if (!strncmp(b, "/*", 2)) {
      b = strstr(b + 2, "*/");
      if (!b) return false;
      b += 2;
    } else
      return false;
  }
  if (b != start) return false;
  *left = a + strspn(a, " \t\r\n");
  *right = body.end + strspn(body.end, " \t\r\n");
  return true;
}

static bool genesis_identical(const GenesisSources *a, const GenesisSources *b) {
  if (a->count != b->count) return false;
  for (size_t i = 0; i < a->count; ++i) {
    const char *text = genesis_source(b, a->files[i].name);
    if (!text || strcmp(a->files[i].raw_source, text)) return false;
  }
  return true;
}

static bool genesis_compare_file(GenesisImage *next, const char *file, const char *a, const char *b) {
  if (!b) return false;
  if (!strcmp(a, b)) return true;
  if (strstr(a, "\\\n") || strstr(b, "\\\n") || strstr(a, "\\\r") || strstr(b, "\\\r"))
    return false;
  const char *left = a, *right = b;
  for (size_t i = 0; i < next->count; ++i) {
    GenesisDefinition *d = &next->defs[i];
    if (strcmp(d->file, file)) continue;
    GenesisCodeBody y = genesis_code_body(b, d);
    if (!y.end) return false;
    if (!d->prior) {
      if (!genesis_skip_definition(&left, &right, b, d, y)) return false;
      d->dirty = true;
      continue;
    }
    GenesisCodeBody x = genesis_code_body(a, d->prior);
    if (!x.end || !genesis_same_span(left, x.start, right, y.start)) return false;
    if (!genesis_same_span(x.start, x.end, y.start, y.end)) {
      if (x.restricted || y.restricted) return false;
      d->dirty = true;
    }
    left = x.end;
    right = y.end;
  }
  return !strcmp(left, right);
}

static bool genesis_compatible(GenesisImage *old, GenesisImage *next) {
  GenesisSources *before = old->sources;
  if (before->count != next->sources->count) return false;
  size_t matches = 0;
  for (size_t i = 0; i < next->count; ++i) {
    GenesisDefinition *d = next->defs + i;
    for (size_t j = 0; j < old->count; ++j) {
      GenesisDefinition *prior = old->defs + j;
      if (strcmp(d->name, prior->name) || strcmp(d->file, prior->file)) continue;
      d->prior = prior;
      ++matches;
      break;
    }
  }
  if (matches != old->count) return false;
  for (size_t i = 0; i < before->count; ++i) {
    GenesisFile f = before->files[i];
    if (!genesis_compare_file(next, f.name, f.raw_source, genesis_source(next->sources, f.name))) return false;
  }
  // Invalidate direct callers before MIR_link inlines their callees. An
  // indirect call will already pass through the original stable address.
  for (size_t i = 0; i < next->count; ++i) {
    GenesisDefinition *d = next->defs + i;
    if (!d->prior && !d->dirty) return false;
  }
  bool more;
  do {
    more = false;
    for (size_t i = 0; i < next->count; ++i) {
      GenesisDefinition *d = next->defs + i;
      if (d->dirty) continue;
      MIR_func_t fn = d->item->u.func;
      for (MIR_insn_t op = DLIST_HEAD(MIR_insn_t, fn->insns); op; op = DLIST_NEXT(MIR_insn_t, op)) {
        if (!MIR_call_code_p(op->code) || op->nops < 2 || op->ops[1].mode != MIR_OP_REF) continue;
        MIR_item_t ref = op->ops[1].u.ref;
        for (size_t j = 0; j < next->count; ++j) {
          GenesisDefinition *callee = next->defs + j;
          if (callee->dirty &&
              (ref == callee->item ||
               (ref->item_type == MIR_forward_item && !strcmp(ref->u.forward_id, callee->name)))) {
            more = d->dirty = true;
            break;
          }
        }
        if (d->dirty) break;
      }
    }
  } while (more);
  for (size_t i = 0; i < next->count; ++i)
    if (next->defs[i].dirty && !strcmp(next->defs[i].name, "init")) return false;
  return true;
}

// New functions may be interleaved with the original objects. Every other
// named symbol must still occur in its original order and with its old kind.
static bool genesis_index_symbols(GenesisImage *p, GenesisImage *old) {
  size_t n = 0;
  EACH_ITEM(p, it) if (genesis_program_name(p->ctx, it))++ n;
  p->symbols = calloc(n, sizeof(GenesisSymbol));
  if (!p->symbols) return false;
  size_t matched = 0;
  EACH_ITEM(p, it) {
    const char *name = genesis_program_name(p->ctx, it);
    if (!name) continue;
    GenesisSymbol *s = &p->symbols[p->symbol_count++];
    s->item = it;
    s->name = name;
    if (!old) continue;
    if (matched < old->symbol_count) {
      GenesisSymbol *prior = old->symbols + matched;
      if (prior->item->item_type == it->item_type && !strcmp(prior->name, name)) {
        s->entry = prior->entry;
        ++matched;
        continue;
      }
    }
    size_t i = 0;
    while (i < p->count && (p->defs[i].item != it || p->defs[i].prior))
      ++i;
    if (i == p->count) return false;
  }
  return !old || matched == old->symbol_count;
}

static bool genesis_link_image(GenesisImage *p, GenesisImage *old) {
  if (!genesis_index_symbols(p, old)) return false;
  MIR_context_t ctx = p->ctx;
  MIR_load_module(ctx, p->module);
  MIR_gen_init(ctx);
  MIR_gen_set_optimize_level(ctx, 2);
  MIR_link(ctx, old ? NULL : MIR_set_gen_interface, genesis_resolve);

  for (size_t i = 0; i < p->symbol_count; ++i) {
    GenesisSymbol *s = p->symbols + i;
    s->private_address = s->item->addr;
    if (!s->entry) s->entry = s->private_address;
    s->item->addr = s->entry;
  }
  if (old) {
    EACH_ITEM(p, it) if (it->item_type == MIR_forward_item) it->addr = it->ref_def->addr;
    for (size_t i = 0; i < p->symbol_count; ++i) {
      GenesisSymbol *s = p->symbols + i;
      if (s->item->item_type != MIR_func_item) continue;
      size_t j = 0;
      while (j < p->count && p->defs[j].item != s->item)
        ++j;
      if (j == p->count || !p->defs[j].dirty) continue;
      // Generate against live globals and stable function entries, but only
      // let MIR redirect the candidate's own thunk until generation succeeds.
      s->item->addr = s->private_address;
      MIR_gen(ctx, s->item);
      s->item->addr = s->entry;
    }
    for (size_t i = 0; i < p->count; ++i) {
      GenesisDefinition *d = p->defs + i;
      if (d->dirty) _MIR_redirect_thunk(ctx, d->item->addr, d->item->u.func->call_addr);
    }
    // MIR_finish must release this generation's storage, never the old one.
    for (size_t i = 0; i < p->symbol_count; ++i)
      p->symbols[i].item->addr = p->symbols[i].private_address;
  }
  MIR_gen_finish(ctx);
  return true;
}
