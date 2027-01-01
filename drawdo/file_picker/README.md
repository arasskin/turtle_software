# Native file selection

Small C99 interface for selecting one file or picture on Android and iOS.
The system owns the picker UI. There is no Sokol, Datafriend, image decoder,
AndroidX, or text-buffer dependency.

```c
#include "drawdo_file_picker.h"

// At event-loop startup; optional if the app polls every frame:
drawdo_file_picker_notify(drawdo_native_loop_wake);

// On a button press (false means busy, invalid kind, or unavailable bridge):
drawdo_file_picker_open(FILE_PICKER_PHOTO); // FILE_PICKER_FILE opens the file browser

// In the app's event processing:
DrawdoFilePickerResult result = {0};
if (drawdo_file_picker_poll(&result)) {
  if (result.status == FILE_PICKER_SELECTED) {
    // result.path works with fopen(). Import/decode it here, or hand the
    // owned result to your worker. Copy/move the file if it should persist.
    import_picture(result.path, result.name, result.mime, result.size);
  } else if (result.status == FILE_PICKER_ERROR) {
    show_error(result.error);
  }
  // Cancellation requires no action. Release deletes the temporary file.
  drawdo_file_picker_free(&result);
}

// Before closing the event loop:
drawdo_file_picker_notify(NULL);
```

`import_picture`, `show_error`, and `drawdo_native_loop_wake` are app functions, not library
requirements. The wake callback may run on a worker thread and must only signal
the app loop. Application work happens when the app polls. There is one pending
request/result; opening another is refused until the previous result is polled.
Different results may remain owned by the caller simultaneously. Do not copy an
owned result struct and free both copies.

Selection and file preparation are asynchronous. Files are copied in the
background into private temporary storage, then handed to C as a filesystem
path. Android streams through a 64 KiB buffer; iOS uses a filesystem copy.
No image is decoded, resized, or uploaded. Photo formats such as HEIC and GIF
remain possible; decoding, orientation handling, permanent storage and syncing
belong to the caller. The filename and MIME type are provider metadata, not
validated content or a safe destination path. Temporary files are not durable
storage: free results promptly, and import files you want to retain.

User cancellation and errors have separate statuses. Cloud downloads and slow
providers can take time; no progress UI or multi-selection API is added here.
Requests do not survive process death. An interrupted process may leave a
temporary file in its cache, which the OS can reclaim.

## Android setup

Link the CMake target `file_picker` and compile the Java source under
`file_picker/android/java/` alongside the app's Java sources. Load the app's
native library before constructing the bridge. Choose an unused 16-bit request
code and forward these activity hooks:

```java
private dev.drawdo.filepicker.FilePicker picker;

@Override public void onCreate(android.os.Bundle state) {
    // Before starting a NativeActivity/Sokol loop, after loading its library:
    picker = new dev.drawdo.filepicker.FilePicker(this, 0x4f50);
    super.onCreate(state);
}
@Override protected void onActivityResult(int request, int result, android.content.Intent data) {
    if (picker != null && picker.onActivityResult(request, result, data)) return;
    super.onActivityResult(request, result, data);
}
@Override protected void onDestroy() {
    if (picker != null) picker.close();
    super.onDestroy();
}
```

Closing the bridge cancels its outstanding request and drops the native Java
reference. Call it on destruction, **not on pause**: opening a system picker
normally pauses the activity. Pump the C result queue again when the app resumes.
Use one installed bridge per process.

The photo path tries `android.provider.action.PICK_IMAGES`, then falls back to
`ACTION_OPEN_DOCUMENT` filtered to `image/*` when unavailable. Generic files use
`ACTION_OPEN_DOCUMENT` with `*/*`. Neither needs broad storage/photo-library
permissions. No persistent URI grant is retained: the selected content is
imported immediately using its temporary read grant. See Android's
[photo picker documentation](https://developer.android.com/training/data-storage/shared/photo-picker)
and [Storage Access Framework](https://developer.android.com/training/data-storage/shared/documents-files).

## iOS setup

Requires iOS 14+ (the current apps target iOS 15). Link `file_picker`; CMake adds
UIKit, PhotosUI and UniformTypeIdentifiers. Initialize on the main thread using
the app window, for example during Sokol platform initialization:

```c
#include "drawdo_file_picker_native.h"
drawdo_file_picker_apple_init((void *)sapp_ios_get_window());
```

`PHPickerViewController` handles photos without requesting full photo-library
access. `UIDocumentPickerViewController` handles files; the adapter coordinates
a read while it holds scoped access, and copies into private temporary storage.
The photo-provider URL is copied before its completion callback returns, since
that URL is temporary. See Apple's
[photo picker guide](https://developer.apple.com/documentation/photokit/selecting-photos-and-videos-in-ios)
and [file representation lifetime](https://developer.apple.com/documentation/foundation/nsitemprovider/loadfilerepresentation(fortypeidentifier:completionhandler:)).

The library is standalone. The Friends demo has a temporary **Pick photo** button
that opens it and reports the selected filename and size; it then frees the
temporary file.
