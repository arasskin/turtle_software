#import "datafriend_volume_channel.h"
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <sys/stat.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <fcntl.h>

enum { MaxFrame = 8 * 1024 * 1024 };
NSDictionary *datafriend_volume_error(int error) {
  return @{@"error" : @(error)};
}
// FSKit's app sandbox permits outbound TCP but denies filesystem Unix sockets.
// Only the private, security-scoped resource carries the per-turn credentials.
static int datafriend_volume_channel(uint16_t port) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0)
    return -1;
  fcntl(fd, F_SETFD, FD_CLOEXEC);
  struct sockaddr_in addr = {.sin_family = AF_INET,
                             .sin_len = sizeof addr,
                             .sin_port = htons(port),
                             .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
  int rc = port ? connect(fd, (void *)&addr, sizeof addr) : bind(fd, (void *)&addr, sizeof addr);
  if (rc || (!port && (listen(fd, 16) || fcntl(fd, F_SETFL, O_NONBLOCK)))) {
    close(fd);
    return -1;
  }
  return fd;
}
int datafriend_volume_listen(NSString *dir, NSData *key) {
  int fd = datafriend_volume_channel(0);
  if (fd < 0)
    return -1;
  struct sockaddr_in addr;
  socklen_t len = sizeof addr;
  NSString *path = [dir stringByAppendingPathComponent:@"host"];
  if (getsockname(fd, (void *)&addr, &len) || ![@{
        @"port" : @(ntohs(addr.sin_port)),
        @"key" : key
      } writeToURL:[NSURL fileURLWithPath:path]
                                                  error:nil]) {
    close(fd);
    return -1;
  }
  return fd;
}
static BOOL datafriend_volume_transfer(int fd, void *data, size_t size, BOOL writing) {
  char *p = data;
  while (size) {
    ssize_t n = writing ? write(fd, p, size) : read(fd, p, size);
    if (n < 0 && errno == EAGAIN) {
      struct pollfd f = {.fd = fd, .events = writing ? POLLOUT : POLLIN};
      if (poll(&f, 1, 4000) > 0)
        continue;
    }
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      return NO;
    p += n;
    size -= n;
  }
  return YES;
}
static void datafriend_volume_limits(int fd) {
  struct stat st;
  if (fstat(fd, &st) || !S_ISSOCK(st.st_mode))
    return;
  int one = 1;
  struct timeval t = {.tv_sec = 4};
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &t, sizeof t);
}
BOOL datafriend_volume_send(int fd, NSDictionary *message) {
  datafriend_volume_limits(fd);
  NSData *data = [NSPropertyListSerialization dataWithPropertyList:message
                                                            format:NSPropertyListBinaryFormat_v1_0
                                                           options:0
                                                             error:nil];
  if (!data.length || data.length > MaxFrame)
    return NO;
  uint32_t n = htonl((uint32_t)data.length);
  return datafriend_volume_transfer(fd, &n, 4, YES) && datafriend_volume_transfer(fd, (void *)data.bytes, data.length, YES);
}
NSDictionary *datafriend_volume_receive(int fd, NSData *key) {
  datafriend_volume_limits(fd);
  if (key) {
    uint8_t expected[32];
    if (key.length != sizeof expected || !datafriend_volume_transfer(fd, expected, sizeof expected, NO) ||
        timingsafe_bcmp(key.bytes, expected, sizeof expected))
      return nil;
  }
  uint32_t n;
  if (!datafriend_volume_transfer(fd, &n, 4, NO) || !ntohl(n) || ntohl(n) > MaxFrame)
    return nil;
  NSMutableData *data = [NSMutableData dataWithLength:ntohl(n)];
  if (!datafriend_volume_transfer(fd, data.mutableBytes, data.length, NO))
    return nil;
  id msg = [NSPropertyListSerialization propertyListWithData:data
                                                     options:NSPropertyListImmutable
                                                      format:NULL
                                                       error:nil];
  return [msg isKindOfClass:NSDictionary.class] ? msg : nil;
}
static NSDictionary *datafriend_volume_request_once(NSString *dir, NSDictionary *message) {
  NSDictionary *conf = [NSDictionary
      dictionaryWithContentsOfURL:[NSURL
                                      fileURLWithPath:[dir stringByAppendingPathComponent:@"host"]]
                            error:nil];
  NSData *key = conf[@"key"];
  if (![key isKindOfClass:NSData.class] || key.length != 32 ||
      ![conf[@"port"] isKindOfClass:NSNumber.class] || ![conf[@"port"] unsignedShortValue])
    return datafriend_volume_error(ENOTCONN);
#if defined(DF_CLI)
  // Serialize local clients. No network permission is required in a command sandbox.
  int lock = open([dir stringByAppendingPathComponent:@"host"].fileSystemRepresentation,
                  O_RDONLY | O_EXLOCK | O_CLOEXEC);
  if (lock < 0)
    return datafriend_volume_error(errno);
  int sendFD = open([dir stringByAppendingPathComponent:@"request"].fileSystemRepresentation,
                    O_WRONLY | O_NONBLOCK | O_CLOEXEC);
  int recvFD = open([dir stringByAppendingPathComponent:@"reply"].fileSystemRepresentation,
                    O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  NSString *tag = NSUUID.UUID.UUIDString;
  NSDictionary *reply = nil;
  if (sendFD >= 0 && recvFD >= 0 && datafriend_volume_send(sendFD, @{@"id" : tag, @"message" : message})) {
    do {
      reply = datafriend_volume_receive(recvFD, nil);
    } while (reply && ![reply[@"id"] isEqual:tag]);
  }
  if (sendFD >= 0)
    close(sendFD);
  if (recvFD >= 0)
    close(recvFD);
  close(lock);
  return reply[@"message"] ?: datafriend_volume_error(EIO);
#else
  int fd = datafriend_volume_channel([conf[@"port"] unsignedShortValue]);
  if (fd < 0)
    return datafriend_volume_error(ENOTCONN);
  datafriend_volume_limits(fd);
  NSDictionary *reply = datafriend_volume_transfer(fd, (void *)key.bytes, key.length, YES) && datafriend_volume_send(fd, message)
                            ? datafriend_volume_receive(fd, nil)
                            : nil;
  close(fd);
  return reply ?: datafriend_volume_error(EIO);
#endif
}
NSDictionary *datafriend_volume_request(NSString *dir, NSDictionary *message) {
  // Only an explicit pre-write response permits retry. Never replay a
  // request after a lost reply. Each attempt releases the CLI lock/socket.
  for (unsigned i = 0; i < 600; ++i) {
    NSDictionary *reply = datafriend_volume_request_once(dir, message);
    if (![reply[@"awaitingApproval"] boolValue])
      return reply;
    usleep(200000);
  }
  return datafriend_volume_error(ETIMEDOUT);
}
