#include "font_apple.h"
#import <CoreText/CoreText.h>

// Never publish fonts to the OS. CGFont owns its data provider even after
// a store transaction ends. IDs never alias labels still pinned in the GPU.
enum { FaceCount = 32, FontBudget = 32 << 20 };
static struct {
  ui_font_id id;
  CGFontRef font;
  size_t bytes;
} faces[FaceCount];
static ui_font_id lastID;
static size_t used;
// Keep the selected native face stable across raster, metrics and geometry
// queries. AppKit can return nil for a system design during worker startup.
static NSFont *lastFont;
static ui_font lastStyle;

ui_font_id drawdo_font_register(const void *bytes, size_t length) {
  if (!bytes || !length || length > FontBudget - used || lastID == UINT32_MAX) return 0;
  unsigned i = 0;
  while (i < FaceCount && faces[i].id) ++i;
  if (i == FaceCount) return 0;
  CFDataRef data = CFDataCreate(NULL, bytes, length);
  if (!data) return 0;
  CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
  CFRelease(data);
  if (!provider) return 0;
  CGFontRef font = CGFontCreateWithDataProvider(provider);
  CGDataProviderRelease(provider);
  if (!font) return 0;
  faces[i].font = font;
  faces[i].bytes = length;
  used += length;
  return faces[i].id = ++lastID;
}
void drawdo_font_unregister(ui_font_id face) {
  if (!face) return;
  for (unsigned i = 0; i < FaceCount; ++i) {
    if (faces[i].id != face) continue;
    if (lastStyle.face == face) lastFont = nil;
    CGFontRelease(faces[i].font);
    used -= faces[i].bytes;
    memset(&faces[i], 0, sizeof faces[i]);
    return;
  }
}
void drawdo_text_font_shutdown(void) {
  lastFont = nil;
  for (unsigned i = 0; i < FaceCount; ++i) drawdo_font_unregister(faces[i].id);
}
static CGFontRef lookup(ui_font_id face) {
  if (face)
    for (unsigned i = 0; i < FaceCount; ++i)
      if (faces[i].id == face) return faces[i].font;
  return NULL;
}
bool drawdo_text_font_normalize(ui_font *font) {
  if (!(font->size > 0 && font->size <= 4096) || font->family > UI_FONT_MONOSPACE ||
      font->weight > 900 || font->weight % 100) return false;
  if (!lookup(font->face)) font->face = 0;
  if (!font->weight || font->face) font->weight = 400;
  if (font->face) font->italic = false;
  return true;
}
static NSFont *createFont(ui_font font) {
  CGFontRef custom = lookup(font.face);
  if (custom) return CFBridgingRelease(CTFontCreateWithGraphicsFont(custom, font.size, NULL, NULL));
  const NSFontWeight weights[] = {NSFontWeightUltraLight, NSFontWeightThin, NSFontWeightLight,
      NSFontWeightRegular, NSFontWeightMedium, NSFontWeightSemibold, NSFontWeightBold,
      NSFontWeightHeavy, NSFontWeightBlack};
  NSFontWeight weight = weights[font.weight / 100 - 1];
  NSFont *face = font.family == UI_FONT_MONOSPACE
      ? [NSFont monospacedSystemFontOfSize:font.size weight:weight]
      : [NSFont systemFontOfSize:font.size weight:weight];
  if (!face && font.family == UI_FONT_MONOSPACE) {
    NSFont *base = [NSFont systemFontOfSize:font.size weight:weight];
    NSFontDescriptor *mono = [base.fontDescriptor fontDescriptorWithDesign:NSFontDescriptorSystemDesignMonospaced];
    if (mono) face = [NSFont fontWithDescriptor:mono size:font.size];
    if (!face) face = [NSFont userFixedPitchFontOfSize:font.size];
  }
  if (!face) face = [NSFont systemFontOfSize:font.size weight:weight];
  if (font.italic && face)
    face = [NSFontManager.sharedFontManager convertFont:face toHaveTrait:NSItalicFontMask];
  return face;
}
static NSFont *resolveFont(ui_font font) {
  if (lastFont && lastStyle.face == font.face && lastStyle.size == font.size &&
      lastStyle.family == font.family && lastStyle.weight == font.weight &&
      lastStyle.italic == font.italic) return lastFont;
  lastFont = createFont(font);
  lastStyle = font;
  return lastFont;
}
static CGFloat advance(NSFont *face) {
  return [@"0" sizeWithAttributes:@{NSFontAttributeName:face}].width;
}
bool drawdo_font_measure(ui_font font, ui_font_metrics *out) {
  @autoreleasepool {
    if (!out || !drawdo_text_font_normalize(&font)) return false;
    NSFont *face = resolveFont(font);
    if (!face) return false;
    *out = (ui_font_metrics){advance(face), [[NSLayoutManager new] defaultLineHeightForFont:face],
                             face.ascender, -face.descender};
    return true;
  }
}
NSDictionary *drawdo_text_font_attributes(ui_font font, NSMutableParagraphStyle *style) {
  if (!drawdo_text_font_normalize(&font)) return nil;
  NSFont *face = resolveFont(font);
  if (!face) return nil;
  if (font.family == UI_FONT_MONOSPACE) {
    style.tabStops = @[];
    style.defaultTabInterval = 4 * advance(face);
    return @{NSFontAttributeName:face, NSParagraphStyleAttributeName:style, NSLigatureAttributeName:@0};
  }
  return @{NSFontAttributeName:face, NSParagraphStyleAttributeName:style};
}
