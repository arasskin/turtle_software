#import <AppKit/AppKit.h>
#include "drawdo_ui_text_geometry.h"
#include "drawdo_ui_font_apple.h"

// Match drawdo_ui_text_apple.m. Keep TextKit objects local to the query and the
// UTF-16 boundary here, so callers only deal in offsets into their text.
static NSTextStorage *drawdo_ui_shape(const DrawdoUiStyledTextLayout *line) {
  if (!line || !line->text || !line->length || !(line->font.size > 0 && line->scale > 0 && line->width > 0))
    return nil;
  NSString *s = [[NSString alloc] initWithBytes:line->text length:line->length encoding:NSUTF8StringEncoding];
  if (!s) return nil;
  CGFloat scale = line->scale;
  CGFloat height = floor(line->height * scale) / scale;
  NSMutableParagraphStyle *style = [NSMutableParagraphStyle new];
  style.lineBreakMode = height > 0 ? NSLineBreakByWordWrapping : NSLineBreakByTruncatingTail;
  NSDictionary *attrs = drawdo_ui_text_font_attributes(line->font, style);
  if (!attrs) return nil;
  NSTextStorage *storage = [[NSTextStorage alloc] initWithString:s attributes:attrs];
  NSLayoutManager *layout = [NSLayoutManager new];
  NSTextContainer *box = [[NSTextContainer alloc]
      initWithSize:NSMakeSize(fmax(1, floor(line->width * scale)) / scale, height > 0 ? height : CGFLOAT_MAX)];
  box.lineFragmentPadding = 0;
  if (height <= 0) {
    box.maximumNumberOfLines = 1;
    box.lineBreakMode = NSLineBreakByTruncatingTail;
  }
  [storage addLayoutManager:layout];
  [layout addTextContainer:box];
  [layout ensureLayoutForTextContainer:box];
  return storage;
}

static unsigned drawdo_ui_bytes(NSString *s, NSUInteger index) {
  return (unsigned)[[s substringToIndex:index] lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
}
static DrawdoUiTextRange drawdo_ui_range_of_bytes(NSString *s, NSRange range) {
  return (DrawdoUiTextRange){drawdo_ui_bytes(s,range.location),drawdo_ui_bytes(s,NSMaxRange(range))};
}
static NSUInteger drawdo_ui_character(const DrawdoUiStyledTextLayout *line, NSString *s, unsigned offset) {
  if (!offset) return 0;
  if (offset >= line->length) return s.length;
  while (offset && (line->text[offset] & 0xc0) == 0x80) --offset;
  NSUInteger i = [[NSString alloc] initWithBytes:line->text length:offset encoding:NSUTF8StringEncoding].length;
  return [s rangeOfComposedCharacterSequenceAtIndex:i].location;
}

bool drawdo_ui_get_styled_text_hit(const DrawdoUiStyledTextLayout *line, float x, float y, DrawdoUiTextHit *hit) {
  @autoreleasepool {
    NSTextStorage *storage = drawdo_ui_shape(line);
    NSLayoutManager *layout = storage.layoutManagers.firstObject;
    NSTextContainer *box = layout.textContainers.firstObject;
    if (!hit || ![layout glyphRangeForTextContainer:box].length) return false;
    NSString *s = storage.string;
    CGFloat fraction = 0;
    NSUInteger i = [layout characterIndexForPoint:NSMakePoint(x,y) inTextContainer:box
        fractionOfDistanceBetweenInsertionPoints:&fraction];
    NSRange cluster = [s rangeOfComposedCharacterSequenceAtIndex:(i < s.length ? i : s.length - 1)];
    NSUInteger edge = i >= s.length || fraction >= .5 ? NSMaxRange(cluster) : cluster.location;
    NSRange paragraph = [s paragraphRangeForRange:cluster];
    while (paragraph.length && [[NSCharacterSet newlineCharacterSet] characterIsMember:
           [s characterAtIndex:NSMaxRange(paragraph)-1]]) --paragraph.length;
    *hit = (DrawdoUiTextHit){drawdo_ui_bytes(s,edge),drawdo_ui_range_of_bytes(s,[storage doubleClickAtIndex:cluster.location]),
                        drawdo_ui_range_of_bytes(s,paragraph)};
    return true;
  }
}

bool drawdo_ui_get_styled_text_caret(const DrawdoUiStyledTextLayout *line, unsigned offset, DrawdoUiRect *caret) {
  @autoreleasepool {
    NSTextStorage *storage = drawdo_ui_shape(line);
    NSLayoutManager *layout = storage.layoutManagers.firstObject;
    if (!caret || !layout) return false;
    NSUInteger index = drawdo_ui_character(line,storage.string,offset);
    NSUInteger at = index < storage.length ? index : storage.length - 1;
    NSUInteger glyph = [layout glyphIndexForCharacterAtIndex:at];
    if (!NSLocationInRange(glyph,[layout glyphRangeForTextContainer:layout.textContainers.firstObject])) return false;
    NSRect row = [layout lineFragmentRectForGlyphAtIndex:glyph effectiveRange:NULL];
    NSUInteger n = [layout getLineFragmentInsertionPointsForCharacterAtIndex:at alternatePositions:NO
        inDisplayOrder:NO positions:NULL characterIndexes:NULL];
    CGFloat *positions = calloc(n,sizeof *positions);
    NSUInteger *indexes = calloc(n,sizeof *indexes);
    bool found = false;
    if (positions && indexes) {
      [layout getLineFragmentInsertionPointsForCharacterAtIndex:at alternatePositions:NO
          inDisplayOrder:NO positions:positions characterIndexes:indexes];
      for (NSUInteger j=0;j<n;++j) if (indexes[j]==index) {
        *caret = (DrawdoUiRect){row.origin.x+positions[j],row.origin.y,1/line->scale,row.size.height};
        found = true;
        break;
      }
    }
    free(positions);
    free(indexes);
    return found;
  }
}

unsigned drawdo_ui_get_styled_text_rects(const DrawdoUiStyledTextLayout *line, unsigned start, unsigned end,
                           DrawdoUiRect *rects, unsigned capacity) {
  @autoreleasepool {
    if (end <= start) return 0;
    NSTextStorage *storage = drawdo_ui_shape(line);
    NSLayoutManager *layout = storage.layoutManagers.firstObject;
    if (!layout) return 0;
    NSUInteger a = drawdo_ui_character(line,storage.string,start), b = drawdo_ui_character(line,storage.string,end);
    if (a >= b) return 0;
    NSTextContainer *box = layout.textContainers.firstObject;
    NSRange glyphs = [layout glyphRangeForCharacterRange:NSMakeRange(a,b-a) actualCharacterRange:NULL];
    glyphs = NSIntersectionRange(glyphs,[layout glyphRangeForTextContainer:box]);
    if (!glyphs.length) return 0;
    __block unsigned count = 0;
    [layout enumerateEnclosingRectsForGlyphRange:glyphs withinSelectedGlyphRange:NSMakeRange(NSNotFound,0)
        inTextContainer:box usingBlock:^(NSRect r, BOOL *stop) {
          (void)stop;
          if (NSIsEmptyRect(r)) return;
          if (rects && count < capacity)
            rects[count] = (DrawdoUiRect){r.origin.x,r.origin.y,r.size.width,r.size.height};
          ++count;
        }];
    return count;
  }
}

static DrawdoUiStyledTextLayout drawdo_ui_system_layout(const DrawdoUiTextLayout *line) {
  if (!line) return (DrawdoUiStyledTextLayout){0};
  return (DrawdoUiStyledTextLayout){line->text, line->length, {.size = line->font},
                                 line->scale, line->width, line->height};
}
bool drawdo_ui_get_text_hit(const DrawdoUiTextLayout *line, float x, float y, DrawdoUiTextHit *hit) {
  DrawdoUiStyledTextLayout styled = drawdo_ui_system_layout(line);
  return drawdo_ui_get_styled_text_hit(&styled, x, y, hit);
}
bool drawdo_ui_get_text_caret(const DrawdoUiTextLayout *line, unsigned offset, DrawdoUiRect *caret) {
  DrawdoUiStyledTextLayout styled = drawdo_ui_system_layout(line);
  return drawdo_ui_get_styled_text_caret(&styled, offset, caret);
}
unsigned drawdo_ui_get_text_rects(const DrawdoUiTextLayout *line, unsigned start, unsigned end,
                           DrawdoUiRect *rects, unsigned capacity) {
  DrawdoUiStyledTextLayout styled = drawdo_ui_system_layout(line);
  return drawdo_ui_get_styled_text_rects(&styled, start, end, rects, capacity);
}
