#ifndef LB_OWNER_AUTHORIZATION_H
#define LB_OWNER_AUTHORIZATION_H
#include "codec.h"
#include <sodium.h>
static inline bool lb_auth_initialize(void) { return sodium_init() >= 0; }
static inline bool lb_auth_namespace(lb_bytes key, uint8_t name[LB_NAMESPACE_BYTES]) {
  return crypto_generichash(name, LB_NAMESPACE_BYTES, key.data, key.size, NULL, 0) == 0;
}
static inline void lb_auth_challenge(lb_auth *a) {
  randombytes_buf(a->challenge, sizeof(a->challenge));
  a->sequence = 0;
  a->issued = true;
  a->authenticated = false;
}
/* The caller selects the envelope version from the transport. Only a
 * trusted TLS endpoint supplies the binding, never the request itself. */
static inline bool lb_read_owner_proof(lb_reader *r, lb_bytes packet, lb_bytes binding, lb_request *out) {
  if (binding.size) {
    if (binding.size != LB_BINDING_BYTES) return false;
    out->session = true;
    out->sequence = lb_read_u64(r);
    if (out->sequence) return lb_reader_end(r);
    if (!lb_bytes_equal(lb_take(r, LB_BINDING_BYTES), binding)) return false;
  }
  out->challenge = lb_take(r, LB_CHALLENGE_BYTES);
  if (!binding.size) out->sequence = lb_read_u64(r);
  out->signature = lb_take(r, LB_SIGNATURE_BYTES);
  if (!lb_reader_end(r) || packet.size < LB_SIGNATURE_BYTES) return false;
  out->signed_bytes = lb_bytes_make(packet.data, packet.size - LB_SIGNATURE_BYTES);
  return true;
}
static inline bool lb_auth_verify(lb_auth *a, const lb_request *r) {
  if (!lb_operation_signed(r->op) || !a->issued || r->sequence != a->sequence ||
      r->public_key.size != crypto_sign_PUBLICKEYBYTES) return false;
  if (r->session && r->sequence) {
    if (!a->authenticated || r->signature.size || r->challenge.size) return false;
  } else {
    if (r->challenge.size != LB_CHALLENGE_BYTES || r->signature.size != crypto_sign_BYTES ||
        sodium_memcmp(r->challenge.data, a->challenge, LB_CHALLENGE_BYTES) ||
        crypto_sign_verify_detached(r->signature.data, r->signed_bytes.data, r->signed_bytes.size,
                                    r->public_key.data)) return false;
    a->authenticated = r->session;
  }
  if (a->sequence == UINT64_MAX)
    a->issued = false;
  else
    ++a->sequence;
  return true;
}
#endif
