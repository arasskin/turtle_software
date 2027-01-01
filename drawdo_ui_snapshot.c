#include "drawdo_ui_snapshot.h"
#include "containers_bytes.h"

/* Host endian, bounded, no pointers. Bind the checksum to the namespace name. */
enum { MAX_BYTES = 8 * 1024 * 1024 };
static uint64_t drawdo_ui_checksum(DatafriendDatabase *ns, const ContainersBytes *data) {
  const uint8_t *name;
  size_t size;
  datafriend_database_name(ns, &name, &size);
  return datafriend_hash_record(datafriend_hash_bytes(name, size), data->data, data->size);
}
bool drawdo_ui_snapshot_write(FILE *file, DatafriendDatabase *ns) {
  if (!datafriend_database_is_scoped(ns))
    return false;
  DatafriendView *v = datafriend_query_once(ns, (DatafriendQuerySpec){.all = true});
  if (!v)
    return false;
  ContainersBytes data = {0};
  bool ok = datafriend_view_valid(v) && containers_bytes_append(&data, "DDS1", 4);
  for (size_t i = 0; ok && i < datafriend_view_size(v); i++) {
    uint64_t key, hash;
    DatafriendSlice value;
    void *box = datafriend_view_at(v, i, &key);
    uint32_t attr = (uint32_t)key;
    if ((attr & DF_SCOPE_MASK) != DF_TRANSIENT)
      continue;
    datafriend_box_value(box, &value.data, &value.size, &hash);
    uint32_t header[] = {(uint32_t)(key >> 32), attr, (uint32_t)value.size};
    ok = value.size <= 65527 && data.size + sizeof(header) + value.size <= MAX_BYTES &&
         containers_bytes_append(&data, header, sizeof(header)) &&
         containers_bytes_append(&data, value.data, value.size);
  }
  datafriend_view_release(v);
  if (ok) {
    uint64_t sum = drawdo_ui_checksum(ns, &data);
    ok = fwrite(&sum, sizeof(sum), 1, file) == 1 &&
         fwrite(data.data, 1, data.size, file) == data.size;
  }
  containers_bytes_free(&data);
  return ok;
}
bool drawdo_ui_snapshot_read(FILE *file, DatafriendDatabase *ns, bool (*accept)(uint32_t, uint32_t, DatafriendSlice)) {
  uint64_t sum;
  if (!datafriend_database_is_scoped(ns) || fread(&sum, sizeof(sum), 1, file) != 1)
    return false;
  ContainersBytes data = {0};
  uint8_t block[4096];
  DatafriendEdit edit = {0};
  bool ok = false;
  size_t n;
  while ((n = fread(block, 1, sizeof(block), file))) {
    if (data.size + n > MAX_BYTES || !containers_bytes_append(&data, block, n))
      goto done;
  }
  if (ferror(file) || data.size < 4 || memcmp(data.data, "DDS1", 4) ||
      drawdo_ui_checksum(ns, &data) != sum)
    goto done;
  for (size_t pos = 4; pos < data.size;) {
    uint32_t header[3];
    if (data.size - pos < sizeof(header))
      goto done;
    memcpy(header, data.data + pos, sizeof(header));
    pos += sizeof(header);
    uint32_t id = header[0], attr = header[1], length = header[2];
    if ((attr & DF_SCOPE_MASK) != DF_TRANSIENT || length > 65527 || length > data.size - pos)
      goto done;
    DatafriendSlice value = {data.data + pos, length};
    pos += length;
    if ((!accept || accept(id, attr, value)) &&
        !datafriend_set(&edit, id, attr, datafriend_encoded(value.data, value.size)))
      goto done;
  }
  ok = !edit.count || datafriend_edit_apply(ns, &edit) == DF_OK;
done:
  datafriend_edit_free(&edit);
  containers_bytes_free(&data);
  return ok;
}
