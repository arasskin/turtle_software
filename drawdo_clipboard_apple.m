#include "drawdo_clipboard.h"
#include "drawdo_text_buffers_text.h"
#import <UIKit/UIKit.h>
bool drawdo_clipboard_set(const char *utf8) {
  if (!utf8)
    return false;
  NSString *text = [[NSString alloc] initWithBytes:utf8
                                            length:strlen(utf8)
                                          encoding:NSUTF8StringEncoding];
  if (!text)
    return false;
  UIPasteboard.generalPasteboard.string = text;
  return true;
}
bool drawdo_clipboard_get(ContainersBytes *out) {
  NSString *text = UIPasteboard.generalPasteboard.string ?: @"";
  NSData *bytes = [text dataUsingEncoding:NSUTF8StringEncoding];
  return bytes && drawdo_text_buffers_valid(bytes.bytes, bytes.length) &&
         containers_bytes_set(out, bytes.bytes, bytes.length);
}
