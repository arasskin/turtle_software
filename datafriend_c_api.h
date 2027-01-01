#pragma once
#include <stddef.h>
#include <stdint.h>
#if defined(_WIN32)
#define DF_API __declspec(dllexport)
#else
#define DF_API __attribute__((visibility("default"),used))
#endif
#ifdef __cplusplus
extern "C" {
#endif
typedef struct DatafriendBuffer { uint8_t* data; size_t size; } DatafriendBuffer;
DF_API void* datafriend_alloc(size_t size);
DF_API void datafriend_free(void* memory);
// Named identity: load/create in the platform secure store. Returns opaque
// handle + owned 32-byte public key; null + error on failure. No seed export.
// ephemeral=1 explicitly creates an unpersisted test identity; 0 is production.
DF_API void* datafriend_identity_open(const uint8_t* alias, size_t size, int ephemeral, DatafriendBuffer* reply);
// Only signs an LBS6 write envelope matching this key.
// Returns owned 64-byte Ed25519 signature, or error. Calls must be serialized.
DF_API int datafriend_identity_sign(void* identity, const uint8_t* message, size_t size, DatafriendBuffer* reply);
// Signs DFM1 || BE32(context size) || context || BE32(message size) || message.
// Domain separation prevents application signatures from authorizing LBS writes.
// Context: 1..128 bytes, message: at most 64 KiB. Same ownership as identity_sign.
DF_API int datafriend_identity_sign_message(void* identity, const uint8_t* context, size_t context_size,
                                   const uint8_t* message, size_t size, DatafriendBuffer* reply);
// Wipes the in-memory key. Does not delete the stored identity.
DF_API void datafriend_identity_close(void* identity);
// Numeric binding ABI version, independent of application attributes.
DF_API uint32_t datafriend_api_version(void);
// Return null and fill error on failure. Every successful open must be closed.
// Durability: 0 = buffered, 1 = sync, 2 = async flush.
DF_API void* datafriend_open(const uint8_t* directory, size_t size, int durable, DatafriendBuffer* error);
DF_API void* datafriend_open_database(const uint8_t* directory, size_t size,
                               const uint8_t* name, size_t name_size, int durable, DatafriendBuffer* error);
DF_API void datafriend_close(void* engine);
// Flush and release even on error. Use datafriend_close only for no-throw finalization.
DF_API int datafriend_close_checked(void* engine, DatafriendBuffer* error);
// Protocol version 2 (see README). 0 success, 1 error. Caller frees reply.data.
// Calls execute directly on the caller; serialize all engine/result access.
// Blocking, non-leaf FFI. No callbacks into Dart are made.
DF_API int datafriend_call(void* engine, const uint8_t* request, size_t size, DatafriendBuffer* reply);
// Shared live query map, updated in place. Callers MUST serialize result reads,
// edits, imports, unsubscribe and close on one application thread. No read locks.
// After unsubscribe/engine close a retained handle keeps its final result.
DF_API void* datafriend_result(void* engine, uint64_t view, DatafriendBuffer* error);
// Encoded u64 count. All buffers are caller-freed.
DF_API int datafriend_result_info(void* result, DatafriendBuffer* reply);
DF_API int datafriend_result_same(void* left, void* right);
DF_API int datafriend_result_list(void* result, DatafriendBuffer* reply);
// Latest evaluated change summary: u8 reset, u8 membership, u32 entity count +
// u32 IDs, u32 attribute count + u32 attribute IDs. Owned reply.
// Read during the corresponding notification; this is not an event history.
DF_API int datafriend_result_changes(void* result, DatafriendBuffer* reply);
// Direct reads accept any nonzero uint32 attribute ID.
// 0 present (borrowed buffer), 1 absent, -1 error. Never free this buffer.
// Consume before any edit/close; Dart converts/copies values before returning.
DF_API int datafriend_result_value(void* result,uint32_t entity,uint32_t attribute,DatafriendBuffer* borrowed);
// Owned host-endian uint32 entity IDs, sorted by optional int64 attributes then ID.
DF_API int datafriend_result_entities(void* result,uint32_t order,uint32_t secondary,DatafriendBuffer* reply);
// One projected entity's attributes: u32 count + u32 IDs.
// Owned reply; missing entity returns an empty list. No values are copied.
DF_API int datafriend_result_attributes(void* result,uint32_t entity,DatafriendBuffer* reply);
// find: entity ID, -1 absent, -2 error. count: nonnegative, -1 error.
DF_API int64_t datafriend_result_find(void* result,uint32_t attribute,const uint8_t* value,size_t size);
DF_API int64_t datafriend_result_count_value(void* result,uint32_t attribute,const uint8_t* value,size_t size);
DF_API void datafriend_result_release(void* result);
#ifdef __cplusplus
}
#endif
