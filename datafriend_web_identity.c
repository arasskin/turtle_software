#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "datafriend_web_c_api.h"
#include "datafriend_web_schema.h"
#include "datafriend_web_protocol_codec.h"
#include "monocypher-ed25519.h"
#include <errno.h>
#ifdef __APPLE__
#include <Security/Security.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif
/* No seed export. Platform code must load an existing key or durably protect
 * the candidate before returning success. Failure never rotates an identity. */
const char *datafriend_web_identity_load(const char *alias, uint8_t seed[32]);
typedef struct DatafriendWebIdentity {
  uint8_t secret[64], public_key[32];
} DatafriendWebIdentity;
static void datafriend_web_identity_error(DatafriendWebBuffer *out, const char *s) {
  out->size = strlen(s);
  out->data = malloc(out->size);
  if (out->data)
    memcpy(out->data, s, out->size);
  else
    out->size = 0;
}
static const char *datafriend_web_random_seed(uint8_t seed[32]) {
#ifdef __APPLE__
  return SecRandomCopyBytes(kSecRandomDefault, 32, seed) == errSecSuccess
             ? NULL
             : "identity randomness unavailable";
#else
  int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return "identity randomness unavailable";
  size_t n = 0;
  while (n < 32) {
    ssize_t rc = read(fd, seed + n, 32 - n);
    if (rc < 0 && errno == EINTR)
      continue;
    if (rc <= 0) {
      close(fd);
      return "identity randomness unavailable";
    }
    n += (size_t)rc;
  }
  close(fd);
  return NULL;
#endif
}
void *datafriend_web_identity_open(const uint8_t *alias, size_t size, int ephemeral, DatafriendWebBuffer *out) {
  uint8_t seed[32] = {0};
  char name[129];
  DatafriendWebIdentity *key = NULL;
  const char *failure = "invalid identity options";
  *out = (DatafriendWebBuffer){0};
  if ((!alias && size) || size > 128 || (ephemeral != 0 && ephemeral != 1) || (!ephemeral && !size))
    goto fail;
  for (size_t i = 0; i < size; ++i) {
    unsigned c = alias[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
          c == '-' || c == '_'))
      goto fail;
  }
  if (size)
    memcpy(name, alias, size);
  name[size] = 0;
  key = calloc(1, sizeof(*key));
  out->data = malloc(32);
  if (!key || !out->data) {
    failure = "out of memory";
    goto fail;
  }
  failure = datafriend_web_random_seed(seed);
  if (failure)
    goto fail;
  if (!ephemeral) {
    failure = datafriend_web_identity_load(name, seed);
    if (failure)
      goto fail;
  }
  crypto_ed25519_key_pair(key->secret, key->public_key, seed);
  crypto_wipe(seed, sizeof(seed));
  memcpy(out->data, key->public_key, 32);
  out->size = 32;
  return key;
fail:
  crypto_wipe(seed, sizeof(seed));
  if (key) {
    crypto_wipe(key, sizeof(*key));
    free(key);
  }
  free(out->data);
  *out = (DatafriendWebBuffer){0};
  datafriend_web_identity_error(out, failure);
  return NULL;
}
int datafriend_web_identity_sign(void *handle, const uint8_t *packet, size_t size, DatafriendWebBuffer *out) {
  DatafriendWebIdentity *key = handle;
  *out = (DatafriendWebBuffer){0};
  const char *failure = "invalid owner write envelope";
  if (!key || !packet || size > 8 * 1024 * 1024 - 64 || size < 13 || memcmp(packet, "LBS\5", 4))
    goto fail;
  DatafriendWebProtocolReader r = {datafriend_web_protocol_bytes_make(packet + 4, size - 4), false};
  uint32_t request = datafriend_web_protocol_read_u32(&r), channel = datafriend_web_protocol_read_u32(&r);
  uint8_t op = datafriend_web_protocol_read_u8(&r);
  if (!request || !channel || (op != 3 && op != 6))
    goto fail;
  DatafriendWebProtocolBytes pub = datafriend_web_protocol_read_blob(&r);
  if (pub.size != 32 || crypto_verify32(pub.data, key->public_key))
    goto fail;
  if (!datafriend_web_protocol_bytes_equal(datafriend_web_protocol_read_blob(&r),
                      datafriend_web_protocol_bytes_make(DATAFRIEND_SCHEMA, sizeof(DATAFRIEND_SCHEMA) - 1)))
    goto fail;
  datafriend_web_protocol_read_u64(&r);
  datafriend_web_protocol_read_u64(&r);
  datafriend_web_protocol_read_blob(&r);
  datafriend_web_protocol_take(&r, 32);
  datafriend_web_protocol_read_u64(&r);
  if (!datafriend_web_protocol_reader_end(&r))
    goto fail;
  out->data = malloc(64);
  if (!out->data) {
    failure = "out of memory";
    goto fail;
  }
  crypto_ed25519_sign(out->data, key->secret, packet, size);
  out->size = 64;
  return 0;
fail:
  datafriend_web_identity_error(out, failure);
  return 1;
}
void datafriend_web_identity_close(void *handle) {
  if (handle) {
    crypto_wipe(handle, sizeof(DatafriendWebIdentity));
    free(handle);
  }
}
#if !defined(__APPLE__) && !defined(__ANDROID__)
const char *datafriend_web_identity_load(const char *alias, uint8_t seed[32]) {
  (void)alias;
  (void)seed;
  return "secure identity storage is implemented on Apple and Android only";
}
#endif
const uint8_t *datafriend_web_identity_public(void *p) {
  return p ? ((DatafriendWebIdentity *)p)->public_key : NULL;
}
