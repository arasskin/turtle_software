#import <Foundation/Foundation.h>
#include "mac.h"

const char *drawdo_mac_data_directory(void) {
  static const char *directory;
  if (!directory) {
    NSFileManager *fm = NSFileManager.defaultManager;
    NSURL *root = [fm URLsForDirectory:NSApplicationSupportDirectory
                             inDomains:NSUserDomainMask].firstObject;
    NSURL *app = [root URLByAppendingPathComponent:NSBundle.mainBundle.bundleIdentifier];
    if (![fm createDirectoryAtURL:app withIntermediateDirectories:YES attributes:nil error:nil])
      return NULL;
    directory = strdup(app.fileSystemRepresentation);
  }
  return directory;
}
