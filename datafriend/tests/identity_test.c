#include "littlebear_codec.h"
#include "datafriend_c_api.h"

#include "monocypher-ed25519.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x)                                                                                   \
  do {                                                                                             \
    if (!(x)) {                                                                                    \
      fprintf(stderr, "%d: %s\n", __LINE__, #x);                                                   \
      abort();                                                                                     \
    }                                                                                              \
  } while (0)
static void unhex(uint8_t *out, const char *s) {
  for (; *s; s += 2)
    CHECK(sscanf(s, "%2hhx", out++) == 1);
}
static void reject(void *id, LittlebearBuffer bad) {
  DatafriendBuffer error = {0};
  CHECK(datafriend_identity_sign(id, bad.data, bad.size, &error) != 0);
  datafriend_free(error.data);
}
static LittlebearBuffer envelope(DatafriendBuffer key) {
  LittlebearBuffer w = {0};
  littlebear_append(&w, lb_envelope_magic, 4);
  littlebear_u32(&w, 1);
  littlebear_u32(&w, 2);
  littlebear_u8(&w, 3);
  littlebear_blob(&w, littlebear_bytes_make(key.data, key.size));
  littlebear_u64(&w, 123);
  littlebear_u64(&w, 456);
  char payload[256 * 1024], challenge[32];
  memset(payload, 'x', sizeof(payload));
  memset(challenge, 'c', 32);
  littlebear_blob(&w, littlebear_bytes_make(payload, sizeof(payload)));
  littlebear_append(&w, challenge, 32);
  littlebear_u64(&w, 0);
  CHECK(!w.failed);
  return w;
}
int main(void) {
  uint8_t seed[32], expected[32], signed_empty[64];
  // RFC 8032 test vector 1, independently published seed/public/signature.
  unhex(seed, "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60");
  unhex(expected, "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");
  unhex(signed_empty, "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555f"
                      "b8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b");
  uint8_t secret[64], pub[32], signature[64];
  crypto_ed25519_key_pair(secret, pub, seed);
  crypto_ed25519_sign(signature, secret, NULL, 0);
  CHECK(memcmp(pub, expected, 32) == 0);
  CHECK(memcmp(signature, signed_empty, 64) == 0);
  CHECK(!memcmp(seed, (uint8_t[32]){0}, 32));
  crypto_wipe(secret, sizeof secret);

  DatafriendBuffer a = {0}, b = {0};
  void *first = datafriend_identity_open(NULL, 0, 1, &a);
  void *second = datafriend_identity_open(NULL, 0, 1, &b);
  CHECK(first && second && a.size == 32 && b.size == 32 && memcmp(a.data, b.data, 32));
  LittlebearBuffer packet = envelope(a);
  DatafriendBuffer proof = {0};
  CHECK(datafriend_identity_sign(first, packet.data, packet.size, &proof) == 0);
  CHECK(proof.size == 64);
  CHECK(crypto_ed25519_check(proof.data, a.data, packet.data, packet.size) == 0);
  LittlebearBuffer session = envelope(a);
  session.data[3] = lb_session_magic[3];
  reject(first, session);
  session.size -= 40;
  littlebear_u64(&session, 0);
  littlebear_append(&session, a.data, 32);
  littlebear_append(&session, b.data, 32);
  DatafriendBuffer bound = {0};
  CHECK(datafriend_identity_sign(first, session.data, session.size, &bound) == 0);
  CHECK(crypto_ed25519_check(bound.data, a.data, session.data, session.size) == 0);
  reject(second, session);
  session.data[session.size - 65] = 1;
  reject(first, session);
  datafriend_free(bound.data);
  littlebear_buffer_free(&session);
  LittlebearBuffer optimistic = envelope(a);
  optimistic.data[12] = 6;
  DatafriendBuffer fast_proof = {0};
  CHECK(datafriend_identity_sign(first, optimistic.data, optimistic.size, &fast_proof) == 0);
  CHECK(crypto_ed25519_check(fast_proof.data, a.data, optimistic.data, optimistic.size) == 0);
  CHECK(crypto_ed25519_check(fast_proof.data, a.data, packet.data, packet.size) != 0);
  packet.data[packet.size - 1] ^= 1;
  CHECK(crypto_ed25519_check(proof.data, a.data, packet.data, packet.size) != 0);
  LittlebearBuffer wrong = envelope(b);
  reject(first, wrong);
  littlebear_buffer_free(&wrong);
  reject(first, (LittlebearBuffer){.data = (uint8_t *)"arbitrary protocol", .size = 18});
  packet.size--;
  reject(first, packet);
  packet.size++;
  size_t offsets[] = {3, 7, 11, 12};
  for (size_t i = 0; i < 4; i++) {
    uint8_t saved = packet.data[offsets[i]];
    packet.data[offsets[i]] = 0;
    reject(first, packet);
    packet.data[offsets[i]] = saved;
  }
  CHECK(littlebear_append(&packet, "trailing", 8));
  reject(first, packet);
  littlebear_buffer_free(&packet);
  littlebear_buffer_free(&optimistic);
  const char context[] = "icare.push.v1.POST/v1/notify", message[] = "request";
  DatafriendBuffer app_proof = {0};
  CHECK(datafriend_identity_sign_message(first, (const uint8_t *)context, strlen(context),
                                 (const uint8_t *)message, strlen(message), &app_proof) == 0);
  LittlebearBuffer framed = {0};
  littlebear_append(&framed, "DFM1", 4);
  littlebear_blob(&framed, littlebear_bytes_make(context, strlen(context)));
  littlebear_blob(&framed, littlebear_bytes_make(message, strlen(message)));
  CHECK(crypto_ed25519_check(app_proof.data, a.data, framed.data, framed.size) == 0);
  CHECK(crypto_ed25519_check(app_proof.data, a.data, (const uint8_t *)message, strlen(message)) !=
        0);
  framed.data[8] ^= 1;
  CHECK(crypto_ed25519_check(app_proof.data, a.data, framed.data, framed.size) != 0);
  littlebear_buffer_free(&framed);
  DatafriendBuffer bad_context = {0};
  CHECK(datafriend_identity_sign_message(first, NULL, 0, NULL, 0, &bad_context) != 0);
  DatafriendBuffer invalid = {0};
  CHECK(!datafriend_identity_open((const uint8_t *)"../bad", 6, 0, &invalid));
  datafriend_identity_close(first);
  datafriend_identity_close(second);
  datafriend_identity_close(NULL);
  datafriend_free(a.data);
  datafriend_free(b.data);
  datafriend_free(proof.data);
  datafriend_free(fast_proof.data);
  datafriend_free(app_proof.data);
  datafriend_free(bad_context.data);
  datafriend_free(invalid.data);
  puts("native identities: RFC8032, isolated handles, signature verification, envelope rejection "
       "passed");
}
