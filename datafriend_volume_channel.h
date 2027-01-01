#pragma once
#import <Foundation/Foundation.h>
// Each socket is bound to one session by the host. No caller-supplied session ID.
NSDictionary *datafriend_volume_request(NSString *directory, NSDictionary *message);
NSDictionary *datafriend_volume_receive(int fd, NSData *key);
BOOL datafriend_volume_send(int fd, NSDictionary *message);
int datafriend_volume_listen(NSString *directory, NSData *key);
NSDictionary *datafriend_volume_error(int error);
