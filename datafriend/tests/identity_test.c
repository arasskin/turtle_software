#include "../../littlebear/codec.h"
#include "datafriend/c_api.h"

#include "monocypher-ed25519.h"
#include <stdio.h>
#include <stdlib.h>
#define check(x)                                                                                   \
  do {                                                                                             \
    if (!(x)) {                                                                                    \
      fprintf(stderr, "%d: %s\n", __LINE__, #x);                                                   \
      abort();                                                                                     \
    }                                                                                              \
  } while (0)
static void unhex(uint8_t *out, const char *s) {
  for (; *s; s += 2)
    check(sscanf(s, "%2hhx", out++) == 1);
}
static void reject(void *id, lb_buffer bad) {
  df_buffer error = {0};
  check(df_identity_sign(id, bad.data, bad.size, &error) != 0);
  df_free(error.data);
}
static lb_buffer envelope(df_buffer key) {
  lb_buffer w = {0};
  lb_append(&w, lb_envelope_magic, 4);
  lb_u32(&w, 1);
  lb_u32(&w, 2);
  lb_u8(&w, 3);
  lb_blob(&w, lb_bytes_make(key.data, key.size));
  lb_u64(&w, 123);
  lb_u64(&w, 456);
  char payload[256 * 1024], challenge[32];
  memset(payload, 'x', sizeof(payload));
  memset(challenge, 'c', 32);
  lb_blob(&w, lb_bytes_make(payload, sizeof(payload)));
  lb_append(&w, challenge, 32);
  lb_u64(&w, 0);
  check(!w.failed);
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
  check(memcmp(pub, expected, 32) == 0);
  check(memcmp(signature, signed_empty, 64) == 0);
  check(!memcmp(seed, (uint8_t[32]){0}, 32));
  crypto_wipe(secret, sizeof secret);

  df_buffer a = {0}, b = {0};
  void *first = df_identity_open(NULL, 0, 1, &a);
  void *second = df_identity_open(NULL, 0, 1, &b);
  check(first && second && a.size == 32 && b.size == 32 && memcmp(a.data, b.data, 32));
  lb_buffer packet = envelope(a);
  df_buffer proof = {0};
  check(df_identity_sign(first, packet.data, packet.size, &proof) == 0);
  check(proof.size == 64);
  check(crypto_ed25519_check(proof.data, a.data, packet.data, packet.size) == 0);
  lb_buffer session = envelope(a);
  session.data[3] = lb_session_magic[3];
  reject(first, session);
  session.size -= 40;
  lb_u64(&session, 0);
  lb_append(&session, a.data, 32);
  lb_append(&session, b.data, 32);
  df_buffer bound = {0};
  check(df_identity_sign(first, session.data, session.size, &bound) == 0);
  check(crypto_ed25519_check(bound.data, a.data, session.data, session.size) == 0);
  reject(second, session);
  session.data[session.size - 65] = 1;
  reject(first, session);
  df_free(bound.data);
  lb_buffer_free(&session);
  lb_buffer optimistic = envelope(a);
  optimistic.data[12] = 6;
  df_buffer fast_proof = {0};
  check(df_identity_sign(first, optimistic.data, optimistic.size, &fast_proof) == 0);
  check(crypto_ed25519_check(fast_proof.data, a.data, optimistic.data, optimistic.size) == 0);
  check(crypto_ed25519_check(fast_proof.data, a.data, packet.data, packet.size) != 0);
  packet.data[packet.size - 1] ^= 1;
  check(crypto_ed25519_check(proof.data, a.data, packet.data, packet.size) != 0);
  lb_buffer wrong = envelope(b);
  reject(first, wrong);
  lb_buffer_free(&wrong);
  reject(first, (lb_buffer){.data = (uint8_t *)"arbitrary protocol", .size = 18});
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
  check(lb_append(&packet, "trailing", 8));
  reject(first, packet);
  lb_buffer_free(&packet);
  lb_buffer_free(&optimistic);
  const char context[] = "icare.push.v1.POST/v1/notify", message[] = "request";
  df_buffer app_proof = {0};
  check(df_identity_sign_message(first, (const uint8_t *)context, strlen(context),
                                 (const uint8_t *)message, strlen(message), &app_proof) == 0);
  lb_buffer framed = {0};
  lb_append(&framed, "DFM1", 4);
  lb_blob(&framed, lb_bytes_make(context, strlen(context)));
  lb_blob(&framed, lb_bytes_make(message, strlen(message)));
  check(crypto_ed25519_check(app_proof.data, a.data, framed.data, framed.size) == 0);
  check(crypto_ed25519_check(app_proof.data, a.data, (const uint8_t *)message, strlen(message)) !=
        0);
  framed.data[8] ^= 1;
  check(crypto_ed25519_check(app_proof.data, a.data, framed.data, framed.size) != 0);
  lb_buffer_free(&framed);
  df_buffer bad_context = {0};
  check(df_identity_sign_message(first, NULL, 0, NULL, 0, &bad_context) != 0);
  df_buffer invalid = {0};
  check(!df_identity_open((const uint8_t *)"../bad", 6, 0, &invalid));
  df_identity_close(first);
  df_identity_close(second);
  df_identity_close(NULL);
  df_free(a.data);
  df_free(b.data);
  df_free(proof.data);
  df_free(fast_proof.data);
  df_free(app_proof.data);
  df_free(bad_context.data);
  df_free(invalid.data);
  puts("native identities: RFC8032, isolated handles, signature verification, envelope rejection "
       "passed");
}
