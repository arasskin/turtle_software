#import <AppKit/AppKit.h>
#include "drawdo_text_buffers_apple_macos.h"

static __weak NSWindow *window;
static NSScrollView *box;
static NSTextView *view;
static DrawdoTextBuffersEditorSnapshot pending;
static uint64_t token, revision;
static size_t limit;
static bool suppress, embedded, multiline, submitReturn, retain, finished;
static void (*notify)(void);

void drawdo_text_buffers_editor_apple_init(void *handle) { window = (__bridge NSWindow *)handle; }
void drawdo_text_buffers_editor_native_notify(void (*wake)(void)) { notify = wake; }
void drawdo_text_buffers_editor_macos_focus(void) {
  if (view && !finished)
    [window makeFirstResponder:view];
}
void drawdo_text_buffers_editor_macos_limit(size_t bytes) { limit = bytes; }

static void drawdo_text_buffers_publish(unsigned flags) {
  if (suppress || !view || finished)
    return;
  const char *s = view.string.UTF8String;
  if (!s || !containers_bytes_set(&pending.text, s, strlen(s)))
    return;
  pending.id = token;
  pending.revision = ++revision;
  pending.events |= flags;
  NSRange selection = view.selectedRange,
          marked = view.hasMarkedText ? view.markedRange : NSMakeRange(NSNotFound, 0);
  pending.anchor = selection.location;
  pending.caret = NSMaxRange(selection);
  pending.marked_start = marked.location == NSNotFound ? -1 : (int64_t)marked.location;
  pending.marked_end = marked.location == NSNotFound ? -1 : (int64_t)NSMaxRange(marked);
  if (notify)
    notify();
}
static void drawdo_text_buffers_detach(void) {
  view.delegate = nil;
  if (view && window.firstResponder == view)
    [window makeFirstResponder:window.contentView];
  [box removeFromSuperview];
  box = nil;
  view = nil;
}
static void drawdo_text_buffers_finish(bool cancel) {
  if (!view || finished)
    return;
  if (!cancel)
    [view unmarkText];
  drawdo_text_buffers_publish(cancel ? EDITOR_CANCELLED : EDITOR_SUBMITTED);
  finished = true;
  if (!cancel && retain) {
    view.editable = NO;
    view.selectable = NO;
    if (window.firstResponder == view)
      [window makeFirstResponder:window.contentView];
  } else
    drawdo_text_buffers_detach();
}
@interface DrawdoTextBuffersMacEditor : NSObject <NSTextViewDelegate>
@end
@implementation DrawdoTextBuffersMacEditor
- (void)textDidChange:(NSNotification *)note {
  if (note.object == view)
    drawdo_text_buffers_publish(0);
}
- (void)textViewDidChangeSelection:(NSNotification *)note {
  if (note.object == view)
    drawdo_text_buffers_publish(0);
}
- (BOOL)textView:(NSTextView *)v shouldChangeTextInRange:(NSRange)range replacementString:(NSString *)text {
  if (!text)
    return YES;
  if ([text containsString:@"\0"] ||
      (!multiline &&
       [text rangeOfCharacterFromSet:NSCharacterSet.newlineCharacterSet].location != NSNotFound))
    return NO;
  return !limit || [[v.string stringByReplacingCharactersInRange:range withString:text]
                       lengthOfBytesUsingEncoding:NSUTF8StringEncoding] <= limit;
}
- (BOOL)textView:(NSTextView *)v doCommandBySelector:(SEL)command {
  if (v.hasMarkedText)
    return NO;
  if (command == @selector(insertNewline:) && (submitReturn || !multiline)) {
    if (embedded && !submitReturn)
      [window makeFirstResponder:window.contentView];
    else
      drawdo_text_buffers_finish(false);
    return YES;
  }
  if (command == @selector(cancelOperation:) && !embedded) {
    drawdo_text_buffers_finish(true);
    return YES;
  }
  return NO;
}
@end

static NSColor *drawdo_text_buffers_rgba(uint32_t c) {
  return [NSColor colorWithSRGBRed:(c >> 24) / 255.0
                             green:((c >> 16) & 255) / 255.0
                              blue:((c >> 8) & 255) / 255.0
                             alpha:(c & 255) / 255.0];
}
bool drawdo_text_buffers_platform_editor_layout(uint64_t generation, DrawdoTextBuffersEditorRect r) {
  if (!view || generation != token || !window)
    return false;
  NSView *root = window.contentView;
  CGFloat scale = window.backingScaleFactor;
  CGFloat y = root.isFlipped ? r.y / scale : root.bounds.size.height - (r.y + r.h) / scale;
  box.frame = NSMakeRect(r.x / scale, y, r.w / scale, r.h / scale);
  return true;
}
bool drawdo_text_buffers_platform_editor_open(uint64_t generation, const char *s, DrawdoTextBuffersEditorOptions o) {
  if (!window.contentView || !s || o.axis_y != 0 || o.axis_x < 0)
    return false;
  NSString *text = [NSString stringWithUTF8String:s];
  if (!text)
    return false;
  drawdo_text_buffers_detach();
  containers_bytes_free(&pending.text);
  pending = (DrawdoTextBuffersEditorSnapshot){0};
  token = generation;
  revision = limit = 0;
  embedded = o.embedded;
  multiline = o.multiline;
  submitReturn = o.submit_on_return;
  retain = o.retain_on_submit && !embedded && !o.live;
  finished = false;
  box = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, 100, 32)];
  box.drawsBackground = (o.background & 255) != 0;
  box.backgroundColor = drawdo_text_buffers_rgba(o.background);
  box.hasVerticalScroller = multiline;
  box.scrollerStyle = NSScrollerStyleOverlay;
  box.autoresizingMask = window.contentView.isFlipped ? NSViewMaxYMargin : NSViewMinYMargin;
  view = [[NSTextView alloc] initWithFrame:box.bounds];
  view.richText = NO;
  view.allowsUndo = YES;
  view.drawsBackground = NO;
  view.textColor = drawdo_text_buffers_rgba(o.foreground);
  view.insertionPointColor = view.textColor;
  CGFloat font = o.font_pixels > 0 ? o.font_pixels / window.backingScaleFactor : NSFont.systemFontSize;
  NSFont *face = o.font_name ? [NSFont fontWithName:@(o.font_name) size:font] : nil;
  view.font = face ?: [NSFont systemFontOfSize:font];
  view.automaticQuoteSubstitutionEnabled = NO;
  view.automaticDashSubstitutionEnabled = NO;
  view.automaticTextReplacementEnabled = NO;
  view.automaticSpellingCorrectionEnabled = NO;
  view.minSize = NSZeroSize;
  view.maxSize = NSMakeSize(CGFLOAT_MAX, CGFLOAT_MAX);
  view.verticallyResizable = YES;
  view.horizontallyResizable = !multiline;
  view.autoresizingMask = NSViewWidthSizable;
  view.textContainer.containerSize = NSMakeSize(multiline ? box.contentSize.width : CGFLOAT_MAX, CGFLOAT_MAX);
  view.textContainer.widthTracksTextView = multiline;
  view.textContainerInset = NSMakeSize(1, 4);
  view.string = text;
  if (o.centered)
    view.alignment = NSTextAlignmentCenter;
  if (o.label)
    [view setAccessibilityLabel:@(o.label)];
  box.documentView = view;
  [window.contentView addSubview:box];
  drawdo_text_buffers_platform_editor_layout(token, o.bounds);
  NSUInteger index = text.length;
  if (o.place_at_point) {
    CGFloat scale = window.backingScaleFactor;
    index = [view characterIndexForInsertionAtPoint:NSMakePoint(o.point_x / scale, o.point_y / scale)];
    if (index == NSNotFound)
      index = text.length;
  }
  view.selectedRange = NSMakeRange(index, 0);
  [view scrollRangeToVisible:view.selectedRange];
  static DrawdoTextBuffersMacEditor *delegate;
  if (!delegate)
    delegate = [DrawdoTextBuffersMacEditor new];
  view.delegate = delegate;
  if (!embedded)
    drawdo_text_buffers_editor_macos_focus();
  drawdo_text_buffers_publish(0);
  return true;
}
bool drawdo_text_buffers_platform_editor_poll(DrawdoTextBuffersEditorSnapshot *out) {
  if (!pending.revision)
    return false;
  *out = pending;
  pending = (DrawdoTextBuffersEditorSnapshot){0};
  return true;
}
bool drawdo_text_buffers_platform_editor_set(uint64_t generation, uint64_t expected, const char *s, size_t anchor, size_t caret) {
  if (!view || generation != token || finished)
    return false;
  if (revision != expected || view.hasMarkedText) {
    drawdo_text_buffers_publish(EDITOR_ACK | EDITOR_REJECTED);
    return true;
  }
  NSString *next = [NSString stringWithUTF8String:s];
  if (!next || anchor > next.length || caret > next.length)
    return false;
  suppress = true;
  if (![view.string isEqual:next]) {
    [view.textStorage replaceCharactersInRange:NSMakeRange(0, view.string.length) withString:next];
    [view.undoManager removeAllActions];
  }
  view.selectedRange = NSMakeRange(MIN(anchor, caret), MAX(anchor, caret) - MIN(anchor, caret));
  [view scrollRangeToVisible:view.selectedRange];
  suppress = false;
  drawdo_text_buffers_publish(EDITOR_ACK);
  return true;
}
void drawdo_text_buffers_platform_editor_submit(uint64_t generation) {
  if (generation == token)
    drawdo_text_buffers_finish(false);
}
void drawdo_text_buffers_platform_editor_close(uint64_t generation) {
  if (generation != token)
    return;
  drawdo_text_buffers_detach();
  containers_bytes_free(&pending.text);
  pending = (DrawdoTextBuffersEditorSnapshot){0};
}
