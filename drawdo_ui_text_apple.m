#include "drawdo_ui_raster.h"
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#import <AppKit/AppKit.h>
#include "sokol/sokol_app.h"
#include "drawdo_ui_font_apple.h"
#else
#import <UIKit/UIKit.h>
#endif
bool drawdo_ui_text_raster_init(void) { return true; }
void drawdo_ui_text_raster_shutdown(void) {
#if TARGET_OS_OSX
  drawdo_ui_text_font_shutdown();
#endif
}
static bool drawdo_ui_render(const char *text, DrawdoUiFont font, float raster_scale, int width, int height,
                   bool alternate, float ratio, DrawdoUiTextBitmap *out) {
  memset(out, 0, sizeof(*out));
  @autoreleasepool {
    NSString *string = [[NSString alloc] initWithBytes:text
                                                length:strlen(text)
                                              encoding:NSUTF8StringEncoding];
    if (!string)
      return false;
    bool color = ![string canBeConvertedToEncoding:NSASCIIStringEncoding];
    NSMutableParagraphStyle *paragraph = [NSMutableParagraphStyle new];
    paragraph.lineBreakMode = height > 0 ? NSLineBreakByWordWrapping : NSLineBreakByTruncatingTail;
    /* TextKit chooses optical font metrics in points. Making a font at the pixel
     * size changes its glyph widths; drawing it smaller later cannot undo that. */
#if TARGET_OS_OSX
    NSDictionary *base = drawdo_ui_text_font_attributes(font, paragraph);
    if (!base) return false;
    NSMutableDictionary *attrs = [base mutableCopy];
    if (alternate) {
      NSFont *dekko = [NSFont fontWithName:@"Dekko" size:font.size];
      if (dekko) attrs[NSFontAttributeName] = dekko;
    }
    // Blue has the coverage of black but distinguishes tintable glyphs
    // from the black details in color emoji.
    attrs[NSForegroundColorAttributeName] = color ? NSColor.blueColor : NSColor.blackColor;
#else
    UIFont *face = alternate ? [UIFont fontWithName:@"Dekko" size:font.size] : nil;
    NSDictionary *attrs = @{
      NSFontAttributeName : face ?: [UIFont systemFontOfSize:font.size],
      NSForegroundColorAttributeName : color ? UIColor.magentaColor : UIColor.whiteColor,
      NSParagraphStyleAttributeName : paragraph
    };
#endif
    int w, h, content_width;
    NSLayoutManager *layout = nil;
    __attribute__((objc_precise_lifetime)) NSTextStorage *storage = nil;
    NSRange glyphs = NSMakeRange(0, 0);
    if (height > 0) {
      /* Same TextKit metrics and zero container padding as UITextView. */
      w = MAX(1, width);
      storage = [[NSTextStorage alloc] initWithString:string attributes:attrs];
      layout = [NSLayoutManager new];
      NSTextContainer *container = [[NSTextContainer alloc]
          initWithSize:CGSizeMake(w / raster_scale, height / raster_scale)];
      container.lineFragmentPadding = 0;
      [storage addLayoutManager:layout];
      [layout addTextContainer:container];
      glyphs = [layout glyphRangeForTextContainer:container];
      CGSize used = [layout usedRectForTextContainer:container].size;
      h = (int)MAX(1, MIN(height, ceil(used.height * raster_scale)));
      content_width = (int)MIN(w, ceil(used.width * raster_scale));
    } else {
      CGSize size = [string sizeWithAttributes:attrs];
      w = (int)MAX(1, ceil(size.width * raster_scale) + 2);
      if (width > 0)
        w = MIN(w, width);
      h = (int)MAX(1, ceil(size.height * raster_scale) + 2);
      content_width = w;
    }
    int layout_width = w, layout_height = h;
    w = (int)ceil(w * (double)ratio);
    h = (int)ceil(h * (double)ratio);
    size_t channels = color ? 4 : 1;
    if ((size_t)w > SIZE_MAX / channels / (size_t)h)
      return false;
    size_t stride = (size_t)w * channels;
    uint8_t *data = calloc(h, stride);
    if (!data)
      return false;
    CGColorSpaceRef space = color ? CGColorSpaceCreateDeviceRGB() : NULL;
    CGBitmapInfo format = color ? kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big
                                : (CGBitmapInfo)kCGImageAlphaOnly;
    CGContextRef context = CGBitmapContextCreate(data, w, h, 8, stride, space, format);
    if (space)
      CGColorSpaceRelease(space);
    if (!context) {
      free(data);
      return false;
    }
    CGContextTranslateCTM(context, 0, h);
    CGContextScaleCTM(context, 1, -1);
    CGContextScaleCTM(context, raster_scale * w / layout_width, raster_scale * h / layout_height);
#if TARGET_OS_OSX
    [NSGraphicsContext saveGraphicsState];
    NSGraphicsContext.currentContext =
        [NSGraphicsContext graphicsContextWithCGContext:context flipped:YES];
#else
    UIGraphicsPushContext(context);
#endif
    if (layout)
      [layout drawGlyphsForGlyphRange:glyphs atPoint:CGPointZero];
    else
      [string drawInRect:CGRectMake(0, 0, layout_width / raster_scale, layout_height / raster_scale) withAttributes:attrs];
#if TARGET_OS_OSX
    [NSGraphicsContext restoreGraphicsState];
#else
    UIGraphicsPopContext();
#endif
    CGContextRelease(context);
#if TARGET_OS_OSX
    // Preserve the common magenta marker used by drawdo_ui_text_compact and the GPU.
    if (color)
      for (size_t i = 0; i < stride * h; i += 4)
        if (!data[i] && !data[i + 1] && data[i + 2] == data[i + 3])
          data[i] = data[i + 3];
#endif
    *out = (DrawdoUiTextBitmap){w, h, layout_width, layout_height, data, stride * h, content_width, color};
    return true;
  }
}

bool drawdo_ui_text_raster_render(const char *text, float pixels, int width, int height, bool alternate,
                        float ratio, DrawdoUiTextBitmap *out) {
#if TARGET_OS_OSX
  float scale = sapp_dpi_scale();
#else
  float scale = UIScreen.mainScreen.scale;
#endif
  return drawdo_ui_render(text, (DrawdoUiFont){.size = pixels / scale}, scale, width, height, alternate, ratio, out);
}
#if TARGET_OS_OSX
bool drawdo_ui_text_raster_styled(const char *text, DrawdoUiFont font, float scale, int width, int height,
                        DrawdoUiTextBitmap *out) {
  if (!text || !out || !(scale > 0 && isfinite(scale))) return false;
  return drawdo_ui_render(text, font, scale, width, height, false, 1, out);
}
#endif
