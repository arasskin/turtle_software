/* One bounded, replaceable image per owner. No disk reads, durable
 * revision changes, server history or dependency on a previous image. */
enum { PRESENCE_REFRESH = 1000000, PRESENCE_EXPIRY = 3500000 };

bool df_network_enable_presence(df_network *n) {
  if (!n || n->count || n->pumping)
    return false;
  n->presence = true;
  return true;
}

static bool send_presence(network *n, channel *c, uint64_t now) {
  df_store *s = c->store;
  df_writer w = {0};
  uint32_t count = 0;
  df_u32(&w, 0);
  for (size_t i = 0; i < s->transient.size; ++i) {
    ct_pair p = s->transient.items[i];
    if (df_storage(s, p.key) != DF_PRESENCE)
      continue;
    df_u64(&w, p.key);
    df_blob(&w, df_box_bytes((df_box *)p.value));
    ++count;
  }
  bool ok = memory(n, !w.failed) && w.size == 4 + s->presence_bytes;
  if (ok) {
    df_store32(w.data, count);
    ok = send_request(n, c->id, c, 9, df_written(&w), NULL);
  }
  df_writer_free(&w);
  if (ok) {
    c->presence_sent = s->presence_revision;
    c->presence_at = count ? now + PRESENCE_REFRESH : 0;
  }
  return ok;
}

static bool receive_presence(network *n, channel *c, df_bytes payload) {
  df_store *s = c->store;
  if (!n->presence || c->signer || !s->namespace_id || payload.size > 65536)
    return error(n, "unexpected presence image");
  df_reader r = {payload, false};
  uint32_t count = df_count(&r, 12);
  ct_map image = {0};
  df_writer out = {0};
  bool ok = false;
  for (uint32_t i = 0; i < count; ++i) {
    uint64_t id = df_read64(&r);
    df_bytes value = df_read_blob(&r);
    if (r.failed || df_storage(s, id) != DF_PRESENCE || !(id & 0x3fffffff) ||
        ct_map_get(&image, id))
      goto done;
    df_box *box = df_fact_box(s, value);
    if (!box || !ct_map_put(&image, id, (uintptr_t)box)) {
      df_release(box);
      goto done;
    }
  }
  if (!df_end(&r))
    goto done;
  for (size_t i = 0; i < s->transient.size; ++i) {
    uint64_t id = s->transient.items[i].key;
    if (df_storage(s, id) == DF_PRESENCE && !ct_map_get(&image, id) &&
        !ct_map_put(&image, id, 0))
      goto done;
  }
  if (!df_commit(s, &image, NULL, &out, NULL))
    goto done;
  c->presence_at = count ? now_us() + PRESENCE_EXPIRY : 0;
  ok = publish(n, c, df_written(&out));
done:
  df_boxes_free(&image);
  df_writer_free(&out);
  return ok || error(n, "invalid presence image or commit failed");
}

static bool clear_presence(network *n, channel *c) {
  static const uint8_t empty[4] = {0};
  return c->signer || !c->presence_at || receive_presence(n, c, df_span(empty, 4));
}
