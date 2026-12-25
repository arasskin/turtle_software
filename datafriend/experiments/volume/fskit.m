// Direct invocation of macOS 27 FSKit handlers on one serialized test thread.
// The mounted passthrough test is separate. No module registration or signing here.
#import <FSKit/FSKit.h>
#include "datafriend/borrow.h"
#include "sample.h"
static NSError *failure(int code) {
  return [NSError errorWithDomain:NSPOSIXErrorDomain code:code userInfo:nil];
}

// Model host state on the serialized store thread. In Studio the host must
// own these rights and base revision independently of the filesystem client.
typedef struct {
  df_store *store;
  int64_t baseRevision;
  bool edit, publish;
} Grant;
enum { REVISION = DF_LOCAL | 17 };
static int64_t revision(df_store *s) {
  df_value v;
  int64_t n;
  assert(df_store_get(s, 1, REVISION, &v) == DF_OK && df_value_int(v, &n) == DF_OK);
  return n;
}
static int publish(Grant *grant, NSData *draft) {
  if (!grant->edit || !grant->publish)
    return EACCES;
  if (revision(grant->store) != grant->baseRevision)
    return ESTALE;
  if (!draft.length || draft.length > 60000 || memchr(draft.bytes, 0, draft.length) ||
      ![[NSString alloc] initWithData:draft encoding:NSUTF8StringEncoding])
    return EINVAL;
  // In production compile and trial the workspace before this atomic edit.
  df_edit e = {0};
  bool ok = df_edit_set(&e, 42, SOURCE, df_string(draft.bytes, draft.length)) &&
            df_edit_set(&e, 1, REVISION, df_int(grant->baseRevision + 1)) &&
            df_edit_apply(grant->store, &e) == DF_OK;
  df_edit_free(&e);
  return ok ? 0 : EIO;
}

// One volume is bound to one grant. No lookup by uid or by untrusted path at write time.
@interface ProbeVolume
    : FSVolume <FSVolumeDataCacheHandler, FSVolumeReadWriteHandler, FSVolumeAccessCheckHandler>
@property Grant *grant;
@property(strong) FSItem *pointer, *source;
@property(strong) NSMutableData *draft;

@end
@implementation ProbeVolume
- (BOOL)allowed:(FSItem *)item access:(FSAccessMask)access {
  FSAccessMask valid = FSAccessReadData | FSAccessReadAttributes;
  if (!self.grant)
    return NO;
  if (item == self.source && self.grant->edit)
    valid |= FSAccessWriteData | FSAccessAppendData;
  return (item == self.pointer || item == self.source) && !(access & ~valid);
}
- (void)checkAccessToItem:(FSItem *)item
          requestedAccess:(FSAccessMask)access
                  context:(FSContext *)ctx
             replyHandler:(void (^)(FSCheckAccessResult *, NSError *))reply {
  reply([[FSCheckAccessResult alloc] initWithAccessAllowed:[self allowed:item access:access]], nil);
}
- (void)openItem:(FSItem *)item
           modes:(FSVolumeOpenModes)modes
       cacheMode:(FSDataCacheMode)cache
         context:(FSContext *)ctx
    replyHandler:(void (^)(FSOpenItemResult *, NSError *))reply {
  if (![self allowed:item
              access:modes & FSVolumeOpenModesWrite ? FSAccessWriteData : FSAccessReadData]) {
    reply(nil, failure(EACCES));
    return;
  }
  reply([[FSOpenItemResult alloc] initWithGrantedCoherency:FSKernelCacheCoherencyTypeNoCache], nil);
}
- (void)upgradeItem:(FSItem *)item
          cacheMode:(FSDataCacheMode)cache
            context:(FSContext *)ctx
       replyHandler:(void (^)(FSUpgradeItemResult *, NSError *))reply {
  if (![self allowed:item access:FSAccessReadData]) {
    reply(nil, failure(EACCES));
    return;
  }
  reply([[FSUpgradeItemResult alloc] initWithGrantedCoherency:FSKernelCacheCoherencyTypeNoCache], nil);
}
- (void)closeItem:(FSItem *)item context:(FSContext *)ctx replyHandler:(void (^)(void))reply {
  reply();
}
- (FSItemAttributes *)metadata:(FSItem *)item size:(size_t)n {
  FSItemAttributes *a = [FSItemAttributes new];
  a.type = FSItemTypeFile;
  a.fileID = (FSItemID)(item == self.source ? 6 : 4);
  a.parentID = (FSItemID)(item == self.source ? 3 : FSItemIDRootDirectory);
  a.uid = getuid();
  a.gid = getgid();
  a.linkCount = 1;
  a.mode = [self allowed:item access:FSAccessWriteData] ? 0600 : 0400;
  a.size = n;
  a.allocSize = n;
  struct timespec now;
  clock_gettime(CLOCK_REALTIME, &now);
  a.modifyTime = a.changeTime = a.birthTime = a.accessTime = now;
  return a;
}
- (NSData *)contents:(FSItem *)item {
  if (item == self.source && self.draft)
    return self.draft;
  df_value raw; df_slice text;
  if (item == self.source && df_store_get(self.grant->store, 42, SOURCE, &raw) == DF_OK &&
      df_value_text(raw, &text) == DF_OK)
    return [NSData dataWithBytes:text.data length:text.size];
  int64_t x;
  if (item == self.pointer && df_store_get(self.grant->store, 0, POINTER_X, &raw) == DF_OK &&
      df_value_int(raw, &x) == DF_OK)
    return [[NSString stringWithFormat:@"%lld\n", (long long)x] dataUsingEncoding:NSUTF8StringEncoding];
  return nil;
}
- (void)readFromFile:(FSItem *)item
              offset:(off_t)offset
              length:(size_t)length
          intoBuffer:(FSMutableFileDataBuffer *)buffer
        replyHandler:(void (^)(FSReadFileResult *, NSError *))reply {
  if (![self allowed:item access:FSAccessReadData]) {
    reply(nil, failure(EACCES));
    return;
  }
  if (offset < 0 || length > buffer.length) {
    reply(nil, failure(EINVAL));
    return;
  }
  NSData *data = [self contents:item];
  if (!data) {
    reply(nil, failure(ENOENT));
    return;
  }
  size_t n = (size_t)offset < data.length ? MIN(length, data.length - offset) : 0;
  if (n)
    memcpy(buffer.mutableBytes, (const char *)data.bytes + offset, n);
  FSReadFileResult *result = [[FSReadFileResult alloc] initWithBytesRead:n
                                                          itemAttributes:[self metadata:item
                                                                                   size:data.length]];
  reply(result, result ? nil : failure(EIO));
}
- (void)writeContents:(NSData *)data
               toFile:(FSItem *)item
             atOffset:(off_t)offset
         replyHandler:(void (^)(FSWriteFileResult *, NSError *))reply {
  if (![self allowed:item access:FSAccessWriteData]) {
    reply(nil, failure(EACCES));
    return;
  }
  if (offset < 0 || offset > 60000 || data.length > 60000 - (size_t)offset) {
    reply(nil, failure(EFBIG));
    return;
  }
  NSMutableData *draft = [[self contents:item] mutableCopy];
  if (!draft) {
    reply(nil, failure(ENOENT));
    return;
  }
  if (data.length) {
    draft.length = MAX(draft.length, offset + data.length);
    memcpy((char *)draft.mutableBytes + offset, data.bytes, data.length);
  }
  FSWriteFileResult *result =
      [[FSWriteFileResult alloc] initWithBytesWritten:data.length
                                       itemAttributes:[self metadata:item size:draft.length]
                                            freeSpace:nil];
  if (result)
    self.draft = draft;
  reply(result, result ? nil : failure(EIO));
}
@end

static void handlers(df_store *store) {
  ProbeVolume *v =
      [[ProbeVolume alloc] initWithVolumeID:[[FSVolumeIdentifier alloc] initWithUUID:NSUUID.UUID]
                                 volumeName:[FSFileName nameWithString:@"DFProbe"]];
  assert(v);
  set(store, 1, REVISION, df_int(1));
  Grant agent = {store, revision(store), true, false};
  v.grant = &agent;
  v.pointer = [FSItem new];
  v.source = [FSItem new];
  // FSKit supplies the context and mutable file buffer only during a mount.
  // This harness uses only volume identity and a length/mutableBytes test double.
  FSContext *unused = nil;
  __block unsigned callbacks = 0;
  [v openItem:v.pointer
             modes:FSVolumeOpenModesRead
         cacheMode:FSDataCacheModeReadWithCache
           context:unused
      replyHandler:^(FSOpenItemResult *r, NSError *e) {
        assert(r && !e);
        callbacks++;
      }];
  [v openItem:v.pointer
             modes:FSVolumeOpenModesWrite
         cacheMode:FSDataCacheModeReadWriteWithCache
           context:unused
      replyHandler:^(FSOpenItemResult *r, NSError *e) {
        assert(!r && e.code == EACCES);
        callbacks++;
      }];
  [v openItem:v.source
             modes:FSVolumeOpenModesWrite
         cacheMode:FSDataCacheModeReadWriteWithCache
           context:unused
      replyHandler:^(FSOpenItemResult *r, NSError *e) {
        assert(r && !e);
        callbacks++;
      }];
  for (int x = 200; x < 300; x++) {
    set(store, 0, POINTER_X, df_int(x));
    NSMutableData *out = [NSMutableData dataWithLength:16];
    [v readFromFile:v.pointer
              offset:0
              length:16
          intoBuffer:(id)out
        replyHandler:^(FSReadFileResult *r, NSError *e) {
          assert(r && !e);
          callbacks++;
        }];
    assert(atoi(out.bytes) == x);
  }
  NSData *edit = [@"2" dataUsingEncoding:NSUTF8StringEncoding];
  [v writeContents:edit
            toFile:v.source
          atOffset:8
      replyHandler:^(FSWriteFileResult *r, NSError *e) {
        assert(r && !e);
        callbacks++;
      }];
  assert([v.draft isEqual:[@"int x = 2;\n" dataUsingEncoding:NSUTF8StringEncoding]]);
  assert(!strcmp(df_store_text_z(store, 42, SOURCE), "int x = 1;\n"));
  assert(publish(&agent, v.draft) == EACCES);
  agent.edit = false;
  agent.publish = true;
  assert(publish(&agent, v.draft) == EACCES);
  [v writeContents:edit
            toFile:v.source
          atOffset:0
      replyHandler:^(FSWriteFileResult *r, NSError *e) {
        assert(!r && e.code == EACCES);
        callbacks++;
      }];
  assert(![v allowed:[FSItem new] access:FSAccessReadData] && callbacks == 105);
  Grant editor = {store, revision(store), true, true}, stale = editor;
  assert(publish(&editor, v.draft) == 0);
  assert(revision(store) == 2 && !strcmp(df_store_text_z(store, 42, SOURCE), "int x = 2;\n"));
  assert(publish(&stale, edit) == ESTALE);
  assert(revision(store) == 2 && !strcmp(df_store_text_z(store, 42, SOURCE), "int x = 2;\n"));
  v.grant = NULL;
  puts("FSKit probe passed 100 fresh reads, draft isolation, revocation, publication and stale "
       "revisions.");
}

int main(void) {
  @autoreleasepool {
    char dir[] = "/private/tmp/df-handler.XXXXXX";
    df_store *s = sampleStore(dir);
    handlers(s);
    closeSample(s, dir);
  }
}
