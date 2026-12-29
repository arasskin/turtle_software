#include "snapshot.h"
#include "containers/bytes.h"

/* Host endian, bounded, no pointers. Bind the checksum to the store namespace. */
enum { MAX_BYTES = 8 * 1024 * 1024 };
static uint64_t checksum(df_store *store, const ct_bytes *data) {
  const uint8_t *name;
  size_t size;
  df_namespace(store, &name, &size);
  return df_hash_record(df_hash_bytes(name, size), data->data, data->size);
}
bool drawdo_snapshot_write(FILE *file, df_store *store) {
  if (!df_store_is_scoped(store))
    return false;
  df_view *v = df_query_once(store, (df_query_spec){.all = true});
  if (!v)
    return false;
  ct_bytes data = {0};
  bool ok = df_view_valid(v) && ct_bytes_append(&data, "DDS1", 4);
  for (size_t i = 0; ok && i < df_view_size(v); i++) {
    uint64_t key, hash;
    df_slice value;
    void *box = df_view_at(v, i, &key);
    uint32_t attr = (uint32_t)key;
    if ((attr & DF_SCOPE_MASK) != DF_TRANSIENT)
      continue;
    df_box_value(box, &value.data, &value.size, &hash);
    uint32_t header[] = {(uint32_t)(key >> 32), attr, (uint32_t)value.size};
    ok = value.size <= 65527 && data.size + sizeof(header) + value.size <= MAX_BYTES &&
         ct_bytes_append(&data, header, sizeof(header)) &&
         ct_bytes_append(&data, value.data, value.size);
  }
  df_view_release(v);
  if (ok) {
    uint64_t sum = checksum(store, &data);
    ok = fwrite(&sum, sizeof(sum), 1, file) == 1 &&
         fwrite(data.data, 1, data.size, file) == data.size;
  }
  ct_bytes_free(&data);
  return ok;
}
bool drawdo_snapshot_read(FILE *file, df_store *store, bool (*accept)(uint32_t, uint32_t, df_slice)) {
  uint64_t sum;
  if (!df_store_is_scoped(store) || fread(&sum, sizeof(sum), 1, file) != 1)
    return false;
  ct_bytes data = {0};
  uint8_t block[4096];
  df_edit edit = {0};
  bool ok = false;
  size_t n;
  while ((n = fread(block, 1, sizeof(block), file))) {
    if (data.size + n > MAX_BYTES || !ct_bytes_append(&data, block, n))
      goto done;
  }
  if (ferror(file) || data.size < 4 || memcmp(data.data, "DDS1", 4) ||
      checksum(store, &data) != sum)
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
    df_slice value = {data.data + pos, length};
    pos += length;
    if ((!accept || accept(id, attr, value)) &&
        !df_set(&edit, id, attr, df_encoded(value.data, value.size)))
      goto done;
  }
  ok = !edit.count || df_edit_apply(store, &edit) == DF_OK;
done:
  df_edit_free(&edit);
  ct_bytes_free(&data);
  return ok;
}
