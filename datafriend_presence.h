/* One bounded, replaceable image per owner. No disk reads, durable
 * revision changes, server history or dependency on a previous image. */
enum { PRESENCE_REFRESH = 1000000, PRESENCE_EXPIRY = 3500000 };

bool datafriend_network_enable_presence(DatafriendNetwork *n) {
  if (!n || n->count || n->pumping)
    return false;
  n->presence = true;
  return true;
}

static bool datafriend_send_presence(DatafriendInternalNetwork *n, DatafriendChannel *c, uint64_t now) {
  DatafriendDatabase *s = c->ns;
  DatafriendWriter w = {0};
  uint32_t count = 0;
  datafriend_u32(&w, 0);
  for (size_t i = 0; i < s->transient.size; ++i) {
    ContainersPair p = s->transient.items[i];
    if (datafriend_fact_storage(s, p.key) != DF_PRESENCE)
      continue;
    datafriend_u64(&w, p.key);
    datafriend_blob(&w, datafriend_box_bytes((DatafriendBox *)p.value));
    ++count;
  }
  bool ok = datafriend_network_memory(n, !w.failed) && w.size == 4 + s->presence_bytes;
  if (ok) {
    datafriend_store32(w.data, count);
    ok = datafriend_send_request(n, c->id, c, 9, datafriend_written(&w), NULL);
  }
  datafriend_writer_free(&w);
  if (ok) {
    c->presence_sent = s->presence_revision;
    c->presence_at = count ? now + PRESENCE_REFRESH : 0;
  }
  return ok;
}

static bool datafriend_receive_presence(DatafriendInternalNetwork *n, DatafriendChannel *c, DatafriendBytes payload) {
  DatafriendDatabase *s = c->ns;
  if (!n->presence || c->signer || !s->namespace_id || payload.size > 65536)
    return datafriend_network_set_error(n, "unexpected presence image");
  DatafriendReader r = {payload, false};
  uint32_t count = datafriend_count(&r, 12);
  ContainersMap image = {0};
  DatafriendWriter out = {0};
  bool ok = false;
  for (uint32_t i = 0; i < count; ++i) {
    uint64_t id = datafriend_read64(&r);
    DatafriendBytes value = datafriend_read_blob(&r);
    if (r.failed || datafriend_fact_storage(s, id) != DF_PRESENCE || !(uint32_t)id ||
        containers_map_get(&image, id))
      goto done;
    DatafriendBox *box = datafriend_fact_box(s, value);
    if (!box || !containers_map_put(&image, id, (uintptr_t)box)) {
      datafriend_release(box);
      goto done;
    }
  }
  if (!datafriend_end(&r))
    goto done;
  for (size_t i = 0; i < s->transient.size; ++i) {
    uint64_t id = s->transient.items[i].key;
    if (datafriend_fact_storage(s, id) == DF_PRESENCE && !containers_map_get(&image, id) &&
        !containers_map_put(&image, id, 0))
      goto done;
  }
  if (!datafriend_commit(s, &image, NULL, &out, NULL))
    goto done;
  c->presence_at = count ? datafriend_now_us() + PRESENCE_EXPIRY : 0;
  ok = datafriend_publish(n, c, datafriend_written(&out));
done:
  datafriend_boxes_free(&image);
  datafriend_writer_free(&out);
  return ok || datafriend_network_set_error(n, "invalid presence image or commit failed");
}

static bool datafriend_clear_presence(DatafriendInternalNetwork *n, DatafriendChannel *c) {
  static const uint8_t empty[4] = {0};
  return c->signer || !c->presence_at || datafriend_receive_presence(n, c, datafriend_span(empty, 4));
}
