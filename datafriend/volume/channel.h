#pragma once
#import <Foundation/Foundation.h>
// Each socket is bound to one session by the host. No caller-supplied session ID.
NSDictionary *DFRequest(NSString *directory, NSDictionary *message);
NSDictionary *DFReceive(int fd, NSData *key);
BOOL DFSend(int fd, NSDictionary *message);
int DFListen(NSString *directory, NSData *key);
NSDictionary *DFError(int error);
