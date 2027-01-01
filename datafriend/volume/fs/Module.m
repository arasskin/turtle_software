#import "Module.h"
#import "../datafriend_volume_channel.h"
#include <unistd.h>
static NSError *err(int e) {
  return e ? [NSError errorWithDomain:NSPOSIXErrorDomain code:e userInfo:nil] : nil;
}
static NSError *failure(NSDictionary *d) { return err([d[@"error"] intValue]); }
@interface Node : FSItem
@property(copy) NSString *path;
@property FSItemID number, parent;
@property BOOL stale;
@property uint64_t lastSize;
@property uint64_t stamp;
@property struct timespec modified;
@end
@implementation Node
@end
static NSString *child(FSItem *p, FSFileName *n) {
  NSString *s = n.string;
  if (!s.length || [s containsString:@"/"] || [s isEqual:@"."] || [s isEqual:@".."])
    return nil;
  Node *node = (Node *)p;
  if (node.stale)
    return nil;
  return node.path.length ? [node.path stringByAppendingFormat:@"/%@", s] : s;
}
static FSItemAttributes *attrs(Node *n, NSDictionary *m) {
  FSItemAttributes *a = [FSItemAttributes new];
  BOOL dir = [m[@"dir"] boolValue];
  a.type = dir ? FSItemTypeDirectory : FSItemTypeFile;
  a.fileID = n.number;
  a.parentID = n.parent;
  a.linkCount = dir ? 2 : 1;
  a.uid = getuid();
  a.gid = getgid();
  a.mode = (dir ? 0500 : 0400) | ([m[@"write"] boolValue] ? 0200 : 0);
  a.size = [m[@"size"] unsignedLongLongValue];
  a.allocSize = a.size;
  n.lastSize = a.size;
  a.flags = 0;
  a.supportsLimitedXAttrs = NO;
  struct timespec t;
  @synchronized(n) {
    uint64_t stamp = [m[@"stamp"] unsignedLongLongValue];
    t = n.modified;
    if (!t.tv_sec || (m[@"stamp"] && stamp != n.stamp)) {
      clock_gettime(CLOCK_REALTIME, &t);
      n.modified = t;
      n.stamp = stamp;
    }
  }
  a.modifyTime = a.changeTime = a.accessTime = a.birthTime = a.addedTime = a.backupTime = t;
  return a;
}
@interface Volume : FSVolume <FSVolumeHandler, FSVolumeDataCacheHandler, FSVolumeReadWriteHandler>
@property(copy) NSString *link;
@property(strong) NSMutableDictionary<NSString *, Node *> *nodes;
@property uint64_t counter;
@property(strong) dispatch_source_t notices;
@end
@implementation Volume
- (Node *)node:(NSString *)path parent:(FSItemID)parent {
  @synchronized(self) {
    Node *n = self.nodes[path];
    if (!n) {
      n = [Node new];
      n.path = path;
      n.number = path.length ? (FSItemID)++_counter : FSItemIDRootDirectory;
      n.parent = parent;
      self.nodes[path] = n;
    }
    return n;
  }
}
- (NSDictionary *)call:(NSString *)op item:(FSItem *)item extra:(NSDictionary *)more {
  Node *n = (Node *)item;
  if (n.stale)
    return datafriend_volume_error(ESTALE);
  if (!n.path.length && [op isEqual:@"stat"])
    return @{@"dir" : @YES};
  NSMutableDictionary *q = [@{@"op" : op, @"path" : n.path} mutableCopy];
  [q addEntriesFromDictionary:more];
  return datafriend_volume_request(_link, q);
}
- (uint64_t)maximumFileSize {
  // Studio exposes logical source files. The host still checks per-field limits.
  return 4 * 1024 * 1024;
}
- (NSInteger)maximumLinkCount {
  return 1;
}
- (NSInteger)maximumNameLength {
  return 255;
}
- (BOOL)restrictsOwnershipChanges {
  return YES;
}
- (BOOL)truncatesLongNames {
  return NO;
}
- (FSVolumeSupportedCapabilities *)supportedVolumeCapabilities {
  FSVolumeSupportedCapabilities *c = [FSVolumeSupportedCapabilities new];
  c.caseFormat = FSVolumeCaseFormatSensitive;
  c.doesNotSupportSettingFilePermissions = YES;
  c.supports64BitObjectIDs = YES;
  return c;
}
- (FSStatFSResult *)volumeStatistics {
  FSStatFSResult *s = [[FSStatFSResult alloc] initWithFileSystemTypeName:@"genesisdf"];
  s.blockSize = 4096;
  s.ioSize = 65536;
  s.totalBlocks = 262144;
  s.freeBlocks = s.availableBlocks = 131072;
  s.totalFiles = UINT32_MAX;
  s.freeFiles = UINT32_MAX - 1;
  return s;
}
- (void)activateVolumeWithOptions:(FSTaskOptions *)o
                     replyHandler:(void (^)(FSActivateResult *, NSError *))reply {
  reply([[FSActivateResult alloc] initWithRootItem:[self node:@"" parent:FSItemIDParentOfRoot]],
        nil);
}
- (void)deactivateVolumeWithOptions:(FSDeactivateOptions)o replyHandler:(void (^)(NSError *))reply {
  reply(nil);
}
- (void)mountWithOptions:(FSTaskOptions *)o replyHandler:(void (^)(NSError *))reply {
  int fd = open([self.link stringByAppendingPathComponent:@"changes"].fileSystemRepresentation,
                O_EVTONLY | O_CLOEXEC);
  if (fd < 0) {
    reply(err(errno));
    return;
  }
  self.notices =
      dispatch_source_create(DISPATCH_SOURCE_TYPE_VNODE, fd, DISPATCH_VNODE_WRITE,
                             dispatch_queue_create("genesis.notifications", DISPATCH_QUEUE_SERIAL));
  __weak Volume *weak = self;
  dispatch_source_set_event_handler(self.notices, ^{
    Volume *v = weak;
    if (!v)
      return;
    NSArray *nodes;
    @synchronized(v) {
      nodes = v.nodes.allValues;
    }
    for (Node *n in nodes) {
      [v setCacheStateForItem:n
                    cacheMode:FSDataCacheModeNone
                coherencyType:FSKernelCacheCoherencyTypeNoCache
              coherencyAction:FSKernelCacheCoherencyActionInvalidate];
    }
  });
  dispatch_source_set_cancel_handler(self.notices, ^{
    close(fd);
  });
  dispatch_resume(self.notices);
  reply(nil);
}
- (void)unmountWithReplyHandler:(void (^)(void))reply {
  if (self.notices)
    dispatch_source_cancel(self.notices);
  reply();
}
- (void)synchronizeWithFlags:(FSSyncFlags)flags replyHandler:(void (^)(NSError *))reply {
  reply(nil);
}
- (void)reclaimItem:(FSItem *)item replyHandler:(void (^)(NSError *))reply {
  reply(nil);
}
- (void)lookupItemNamed:(FSFileName *)name
            inDirectory:(FSItem *)dir
                context:(FSContext *)ctx
           replyHandler:(void (^)(FSLookupItemResult *, NSError *))reply {
  NSString *path = child(dir, name);
  if (!path) {
    reply(nil, err(ENOENT));
    return;
  }
  NSDictionary *m = datafriend_volume_request(_link, @{@"op" : @"stat", @"path" : path});
  if (failure(m)) {
    reply(nil, failure(m));
    return;
  }
  Node *n = [self node:path parent:((Node *)dir).number];
  reply([[FSLookupItemResult alloc] initWithFoundItem:n itemName:name itemAttributes:attrs(n, m)],
        nil);
}
- (void)getAttributes:(FSItemGetAttributesRequest *)request
               ofItem:(FSItem *)item
              context:(FSContext *)ctx
         replyHandler:(void (^)(FSGetAttributesResult *, NSError *))reply {
  NSDictionary *m = [self call:@"stat" item:item extra:nil];
  reply(failure(m) ? nil
                   : [[FSGetAttributesResult alloc] initWithAttributes:attrs((Node *)item, m)],
        failure(m));
}
- (void)setAttributes:(FSItemSetAttributesRequest *)a
               onItem:(FSItem *)item
              context:(FSContext *)ctx
         replyHandler:(void (^)(FSSetAttributesResult *, NSError *))reply {
  BOOL trunc = [a isValid:FSItemAttributeSize];
  NSDictionary *m = [self call:trunc ? @"truncate" : @"stat"
                          item:item
                         extra:trunc ? @{@"length" : @(a.size)} : nil];
  if (trunc && !failure(m))
    a.consumedAttributes = FSItemAttributeSize;
  reply(failure(m) ? nil
                   : [[FSSetAttributesResult alloc] initWithAttributes:attrs((Node *)item, m)
                                                             freeSpace:nil],
        failure(m));
}
- (void)enumerateDirectory:(FSItem *)dir
          startingAtCookie:(FSDirectoryCookie)cookie
                  verifier:(FSDirectoryVerifier)verifier
       providingAttributes:(FSItemGetAttributesRequest *)requested
               usingPacker:(FSDirectoryEntryPacker *)packer
                   context:(FSContext *)ctx
              replyHandler:(void (^)(FSEnumerateDirectoryResult *, NSError *))reply {
  NSDictionary *m = [self call:@"list" item:dir extra:nil];
  if (failure(m)) {
    reply(nil, failure(m));
    return;
  }
  NSArray *entries = m[@"entries"];
  Node *p = (Node *)dir;
  for (NSUInteger i = cookie; i < entries.count; i++) {
    NSDictionary *d = entries[i];
    FSFileName *name = [FSFileName nameWithString:d[@"name"]];
    NSString *path = child(dir, name);
    if (!path) {
      reply(nil, err(EIO));
      return;
    }
    Node *n = [self node:path parent:p.number];
    FSItemAttributes *a = attrs(n, d);
    if (![packer packEntryWithName:name
                          itemType:a.type
                            itemID:a.fileID
                        nextCookie:i + 1
                        attributes:requested ? a : nil])
      break;
  }
  reply([[FSEnumerateDirectoryResult alloc] initWithVerifier:1], nil);
}
- (void)invalidate:(FSItem *)item {
  [self setCacheStateForItem:item
                   cacheMode:FSDataCacheModeNone
               coherencyType:FSKernelCacheCoherencyTypeNoCache
             coherencyAction:FSKernelCacheCoherencyActionInvalidate];
}
- (void)openItem:(FSItem *)item
           modes:(FSVolumeOpenModes)modes
       cacheMode:(FSDataCacheMode)cache
         context:(FSContext *)ctx
    replyHandler:(void (^)(FSOpenItemResult *, NSError *))reply {
  NSDictionary *m = [self call:@"stat" item:item extra:nil];
  NSError *e = failure(m);
  // FSKit retains the previous length even with uncached file contents.
  if (!e && ((Node *)item).lastSize != [m[@"size"] unsignedLongLongValue])
    [self invalidate:item];
  if (!e && (modes & FSVolumeOpenModesWrite) && ![m[@"write"] boolValue])
    e = err(EROFS);
  reply(e ? nil
          : [[FSOpenItemResult alloc] initWithGrantedCoherency:FSKernelCacheCoherencyTypeNoCache],
        e);
}
- (void)upgradeItem:(FSItem *)item
          cacheMode:(FSDataCacheMode)cache
            context:(FSContext *)ctx
       replyHandler:(void (^)(FSUpgradeItemResult *, NSError *))reply {
  reply([[FSUpgradeItemResult alloc] initWithGrantedCoherency:FSKernelCacheCoherencyTypeNoCache],
        nil);
}
- (void)closeItem:(FSItem *)item context:(FSContext *)ctx replyHandler:(void (^)(void))reply {
  reply();
}
- (void)readFromFile:(FSItem *)item
              offset:(off_t)off
              length:(size_t)length
          intoBuffer:(FSMutableFileDataBuffer *)buffer
        replyHandler:(void (^)(FSReadFileResult *, NSError *))reply {
  size_t requested = MIN(length, buffer.length);
  NSDictionary *m = [self call:@"read" item:item extra:@{@"offset":@(off), @"length":@(requested)}];
  NSData *b = m[@"data"];
  if (failure(m) || !b || off < 0) {
    reply(nil, failure(m) ?: err(EIO));
    return;
  }
  // Older hosts return the entire file and omit the range offset.
  NSUInteger base = [m[@"offset"] unsignedIntegerValue];
  if (base > (NSUInteger)off) {
    reply(nil, err(EIO));
    return;
  }
  NSUInteger start = (NSUInteger)off - base;
  size_t n = start >= b.length ? 0 : MIN(requested, b.length - start);
  if (n < requested && ((Node *)item).lastSize > [m[@"size"] unsignedLongLongValue]) {
    reply(nil, err(EAGAIN));
    [self invalidate:item];
    return;
  }
  if (n)
    memcpy(buffer.mutableBytes, (const char *)b.bytes + start, n);
  reply([[FSReadFileResult alloc] initWithBytesRead:n itemAttributes:attrs((Node *)item, m)], nil);
}
- (void)writeContents:(NSData *)data
               toFile:(FSItem *)item
             atOffset:(off_t)off
         replyHandler:(void (^)(FSWriteFileResult *, NSError *))reply {
  NSDictionary *m = [self call:@"write" item:item extra:@{@"offset" : @(off), @"data" : data}];
  reply(failure(m) ? nil
                   : [[FSWriteFileResult alloc] initWithBytesWritten:data.length
                                                      itemAttributes:attrs((Node *)item, m)
                                                           freeSpace:nil],
        failure(m));
  // A scalar can have a shorter canonical representation (e.g. echo adds a newline).
  if (!failure(m) && [m[@"size"] unsignedLongLongValue] < (uint64_t)off + data.length)
    [self invalidate:item];
}
- (void)createItemNamed:(FSFileName *)name
                   type:(FSItemType)type
            inDirectory:(FSItem *)dir
             attributes:(FSItemSetAttributesRequest *)a
                context:(FSContext *)ctx
           replyHandler:(void (^)(FSCreateItemResult *, NSError *))reply {
  NSString *path = child(dir, name);
  if (!path || (type != FSItemTypeFile && type != FSItemTypeDirectory)) {
    reply(nil, err(EINVAL));
    return;
  }
  NSDictionary *m = datafriend_volume_request(
      _link, @{@"op" : type == FSItemTypeDirectory ? @"mkdir" : @"create", @"path" : path});
  if (failure(m)) {
    reply(nil, failure(m));
    return;
  }
  Node *n = [self node:path parent:((Node *)dir).number];
  reply([[FSCreateItemResult alloc]
                initWithNewItem:n
                    newItemName:name
              newItemAttributes:attrs(n, m)
            directoryAttributes:attrs((Node *)dir, @{@"dir" : @YES, @"write" : @YES})
                      freeSpace:nil],
        nil);
}
- (void)removeItem:(FSItem *)item
             named:(FSFileName *)name
     fromDirectory:(FSItem *)dir
           context:(FSContext *)ctx
      replyHandler:(void (^)(FSRemoveItemResult *, NSError *))reply {
  Node *node = (Node *)item;
  if (![node.path isEqual:child(dir, name)]) {
    reply(nil, err(ESTALE));
    return;
  }
  NSDictionary *m = [self call:@"remove" item:item extra:nil];
  if (failure(m)) {
    reply(nil, failure(m));
    return;
  }
  @synchronized(self) {
    node.stale = YES;
    [self.nodes removeObjectForKey:node.path];
  }
  reply([[FSRemoveItemResult alloc]
            initWithItemAttributes:attrs(node, m)
               directoryAttributes:attrs((Node *)dir, @{@"dir" : @YES, @"write" : @YES})
                         freeSpace:nil],
        nil);
}
- (void)renameItem:(FSItem *)item
       inDirectory:(FSItem *)dir
             named:(FSFileName *)name
         toNewName:(FSFileName *)dest
       inDirectory:(FSItem *)other
          overItem:(FSItem *)old
           context:(FSContext *)ctx
      replyHandler:(void (^)(FSRenameItemResult *, NSError *))reply {
  NSString *path = child(other, dest);
  Node *node = (Node *)item;
  if (!path || dir != other || ![node.path isEqual:child(dir, name)]) {
    reply(nil, err(EXDEV));
    return;
  }
  NSDictionary *m = [self call:@"rename" item:item extra:@{@"to" : dest.string}];
  if (failure(m)) {
    reply(nil, failure(m));
    return;
  }
  @synchronized(self) {
    if (old != item)
      ((Node *)old).stale = YES;
    [self.nodes removeObjectForKey:node.path];
    node.path = path;
    self.nodes[path] = node;
  }
  FSItemAttributes *a = attrs((Node *)dir, @{@"dir" : @YES, @"write" : @YES});
  reply([[FSRenameItemResult alloc] initWithNewName:dest
                              renamedItemAttributes:attrs(node, m)
                          sourceDirectoryAttributes:a
                     destinationDirectoryAttributes:a
                                 overItemAttributes:old ? attrs((Node *)old, m) : nil
                                          freeSpace:nil],
        nil);
}
- (void)createLinkToItem:(FSItem *)i
                   named:(FSFileName *)n
             inDirectory:(FSItem *)d
                 context:(FSContext *)c
            replyHandler:(void (^)(FSCreateLinkResult *, NSError *))reply {
  reply(nil, err(ENOTSUP));
}
- (void)createSymbolicLinkNamed:(FSFileName *)n
                    inDirectory:(FSItem *)d
                     attributes:(FSItemSetAttributesRequest *)a
                   linkContents:(FSFileName *)b
                        context:(FSContext *)c
                   replyHandler:(void (^)(FSCreateSymlinkResult *, NSError *))reply {
  reply(nil, err(ENOTSUP));
}
- (void)readSymbolicLink:(FSItem *)i
                 context:(FSContext *)c
            replyHandler:(void (^)(FSReadSymlinkResult *, NSError *))reply {
  reply(nil, err(ENOTSUP));
}
@end
@implementation GenesisFileSystem {
  NSURL *_url;
}
- (void)probeResource:(FSResource *)resource
         replyHandler:(void (^)(FSProbeResult *, NSError *))reply {
  if (![resource isKindOfClass:FSPathURLResource.class]) {
    reply(FSProbeResult.notRecognizedProbeResult, nil);
    return;
  }
  reply([FSProbeResult
            usableProbeResultWithName:@"Genesis"
                          containerID:[[FSContainerIdentifier alloc] initWithUUID:NSUUID.UUID]],
        nil);
}
- (void)loadResource:(FSResource *)r
             options:(FSTaskOptions *)o
        replyHandler:(void (^)(FSVolume *, NSError *))reply {
  if (![r isKindOfClass:FSPathURLResource.class]) {
    reply(nil, err(EINVAL));
    return;
  }
  _url = ((FSPathURLResource *)r).url;
  [_url startAccessingSecurityScopedResource];
  Volume *v = [[Volume alloc] initWithVolumeID:[[FSVolumeIdentifier alloc] initWithUUID:NSUUID.UUID]
                                    volumeName:[FSFileName nameWithString:@"Genesis"]];
  v.link = _url.path;
  v.nodes = [NSMutableDictionary dictionary];
  v.counter = 2;
  self.containerStatus = FSContainerStatus.ready;
  reply(v, nil);
}
- (void)unloadResource:(FSResource *)r
               options:(FSTaskOptions *)o
          replyHandler:(void (^)(NSError *))reply {
  [_url stopAccessingSecurityScopedResource];
  _url = nil;
  reply(nil);
}
@end
