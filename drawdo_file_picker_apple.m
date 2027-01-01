#include "drawdo_file_picker_private.h"
#include "drawdo_file_picker_native.h"
#import <PhotosUI/PhotosUI.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <UIKit/UIKit.h>

static __weak UIWindow *picker_window;
void drawdo_file_picker_apple_init(void *window) { picker_window = (__bridge UIWindow *)window; }

@interface DrawdoFilePickerDelegate : NSObject <PHPickerViewControllerDelegate,
    UIDocumentPickerDelegate, UIAdaptivePresentationControllerDelegate>
@property(nonatomic) uint64_t token;
@property(nonatomic) BOOL handled;
@end
static DrawdoFilePickerDelegate *active;

/* Copy inside the item-provider callback: its URL expires when that callback
 * returns. This runs on a worker, without UIImage decoding or a full-file NSData. */
static void drawdo_file_picker_import_file(uint64_t token, NSURL *source, NSString *name, NSString *mime) {
  NSFileManager *fm = NSFileManager.defaultManager;
  NSURL *target = [NSURL fileURLWithPath:[NSTemporaryDirectory()
      stringByAppendingPathComponent:[@"drawdo-pick-" stringByAppendingString:NSUUID.UUID.UUIDString]]];
  BOOL scoped = [source startAccessingSecurityScopedResource];
  __block NSError *copy_error = nil;
  NSError *coordination_error = nil;
  __block BOOL copied = NO;
  NSFileCoordinator *coordinator = [[NSFileCoordinator alloc] initWithFilePresenter:nil];
  [coordinator coordinateReadingItemAtURL:source options:0 error:&coordination_error
      byAccessor:^(NSURL *url) {
        NSDictionary *attrs = [fm attributesOfItemAtPath:url.path error:&copy_error];
        if ([attrs[NSFileType] isEqual:NSFileTypeRegular])
          copied = [fm copyItemAtURL:url toURL:target error:&copy_error];
      }];
  if (scoped)
    [source stopAccessingSecurityScopedResource];
  NSDictionary *attrs = copied ? [fm attributesOfItemAtPath:target.path error:&copy_error] : nil;
  if (!copied || !attrs) {
    [fm removeItemAtURL:target error:nil];
    NSError *error = coordination_error ?: copy_error;
    drawdo_file_picker_finish(token, FILE_PICKER_ERROR, NULL, NULL, NULL, 0,
                  error.localizedDescription.UTF8String ?: "Cannot import selected file");
    return;
  }
  drawdo_file_picker_finish(token, FILE_PICKER_SELECTED, target.path.UTF8String,
                (name.length ? name : source.lastPathComponent).UTF8String,
                mime.UTF8String, [attrs[NSFileSize] unsignedLongLongValue], NULL);
}

@implementation DrawdoFilePickerDelegate
- (void)presentationControllerDidDismiss:(UIPresentationController *)presentationController {
  (void)presentationController;
  if (self.handled)
    return;
  self.handled = YES;
  if (active == self)
    active = nil;
  drawdo_file_picker_finish(self.token, FILE_PICKER_CANCELLED, NULL, NULL, NULL, 0, NULL);
}
- (void)documentPickerWasCancelled:(UIDocumentPickerViewController *)controller {
  if (self.handled)
    return;
  self.handled = YES;
  [controller dismissViewControllerAnimated:YES completion:^{
    if (active == self)
      active = nil;
    drawdo_file_picker_finish(self.token, FILE_PICKER_CANCELLED, NULL, NULL, NULL, 0, NULL);
  }];
}
- (void)documentPicker:(UIDocumentPickerViewController *)controller
    didPickDocumentsAtURLs:(NSArray<NSURL *> *)urls {
  if (self.handled)
    return;
  self.handled = YES;
  NSURL *url = urls.firstObject;
  [controller dismissViewControllerAnimated:YES completion:^{
    if (active == self)
      active = nil;
    if (!url) {
      drawdo_file_picker_finish(self.token, FILE_PICKER_ERROR, NULL, NULL, NULL, 0, "Picker returned no file");
      return;
    }
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      UTType *type = [UTType typeWithFilenameExtension:url.pathExtension];
      drawdo_file_picker_import_file(self.token, url, url.lastPathComponent, type.preferredMIMEType);
    });
  }];
}
- (void)picker:(PHPickerViewController *)picker didFinishPicking:(NSArray<PHPickerResult *> *)results {
  if (self.handled)
    return;
  self.handled = YES;
  NSItemProvider *provider = results.firstObject.itemProvider;
  [picker dismissViewControllerAnimated:YES completion:^{
    if (active == self)
      active = nil;
    if (!provider) {
      drawdo_file_picker_finish(self.token, FILE_PICKER_CANCELLED, NULL, NULL, NULL, 0, NULL);
      return;
    }
    NSString *identifier = nil;
    for (NSString *candidate in provider.registeredTypeIdentifiers)
      if ([[UTType typeWithIdentifier:candidate] conformsToType:UTTypeImage]) {
        identifier = candidate;
        break;
      }
    if (!identifier) {
      drawdo_file_picker_finish(self.token, FILE_PICKER_ERROR, NULL, NULL, NULL, 0,
                    "Selected item has no image file representation");
      return;
    }
    NSString *name = provider.suggestedName;
    [provider loadFileRepresentationForTypeIdentifier:identifier
        completionHandler:^(NSURL *url, NSError *error) {
          if (!url) {
            drawdo_file_picker_finish(self.token, FILE_PICKER_ERROR, NULL, NULL, NULL, 0,
                          error.localizedDescription.UTF8String ?: "Cannot load selected photo");
            return;
          }
          UTType *type = [UTType typeWithFilenameExtension:url.pathExtension];
          NSString *mime = type.preferredMIMEType ?:
              [UTType typeWithIdentifier:identifier].preferredMIMEType;
          NSString *displayName = name.length ? name : url.lastPathComponent;
          if (!displayName.pathExtension.length && url.pathExtension.length)
            displayName = [displayName stringByAppendingPathExtension:url.pathExtension];
          drawdo_file_picker_import_file(self.token, url, displayName, mime);
        }];
  }];
}
@end

bool drawdo_file_picker_platform_open(uint64_t token, DrawdoFilePickerKind kind) {
  dispatch_async(dispatch_get_main_queue(), ^{
    UIViewController *presenter = picker_window.rootViewController;
    while (presenter.presentedViewController)
      presenter = presenter.presentedViewController;
    if (!presenter || !presenter.view.window || presenter.isBeingDismissed || active) {
      drawdo_file_picker_finish(token, FILE_PICKER_ERROR, NULL, NULL, NULL, 0,
                    "No available window for file selection");
      return;
    }
    DrawdoFilePickerDelegate *delegate = [DrawdoFilePickerDelegate new];
    delegate.token = token;
    active = delegate;
    UIViewController *controller;
    if (kind == FILE_PICKER_PHOTO) {
      PHPickerConfiguration *config = [PHPickerConfiguration new];
      config.filter = PHPickerFilter.imagesFilter;
      config.selectionLimit = 1;
      config.preferredAssetRepresentationMode = PHPickerConfigurationAssetRepresentationModeCurrent;
      PHPickerViewController *photos = [[PHPickerViewController alloc] initWithConfiguration:config];
      photos.delegate = delegate;
      controller = photos;
    } else {
      UIDocumentPickerViewController *files = [[UIDocumentPickerViewController alloc]
          initForOpeningContentTypes:@[UTTypeData] asCopy:NO];
      files.allowsMultipleSelection = NO;
      files.delegate = delegate;
      controller = files;
    }
    controller.presentationController.delegate = delegate;
    [presenter presentViewController:controller animated:YES completion:nil];
  });
  return true;
}
