#import <Foundation/Foundation.h>
#import <CoreText/CoreText.h>
#include "text_internal.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

// The NSString constructor has already validated the bytes. Keep the mapping
// in one temporary table even when a fallback run is right to left.
static size_t *text_byte_offsets(const TextLine *line, size_t units) {
    size_t *offsets=calloc(units+1,sizeof *offsets);
    if (!offsets) return NULL;
    size_t u=0;
    for (size_t i=0;i<line->length;) {
        unsigned char ch=(unsigned char)line->string[i];
        if (u>=units || (ch>=0xf0 && u+1>=units)) { free(offsets); return NULL; }
        offsets[u++]=i;
        if (ch>=0xf0) offsets[u++]=i;
        i+=ch<0x80 ? 1 : ch<0xe0 ? 2 : ch<0xf0 ? 3 : 4;
    }
    if (u!=units) { free(offsets); return NULL; }
    offsets[u]=line->length;
    return offsets;
}

static bool text_cells(TextRecord *r, CTLineRef line, const size_t *offsets, size_t units) {
    r->cells=calloc(units,sizeof *r->cells);
    if (!r->cells) return false;
    // Core Text enumerates visual edges left to right, including caret stops
    // within ligatures. The trailing index denotes the last UTF-16 unit.
    __block size_t first=0;
    __block float left=0;
    __block bool rtl=false, pending=false, valid=true;
    CTLineEnumerateCaretOffsets(line, ^(double x, CFIndex i, bool leading, bool *stop) {
        if (i<0 || (size_t)i>=units || r->cell_count>=units) {
            valid=false;
            *stop=true;
            return;
        }
        size_t boundary=offsets[i+(leading ? 0 : 1)];
        if (!pending) {
            first=boundary;
            left=(float)x;
            rtl=!leading;
        } else {
            size_t start=rtl ? boundary : first, end=rtl ? first : boundary;
            if (start>end || rtl!=leading) {
                valid=false;
                *stop=true;
                return;
            }
            r->cells[r->cell_count++]=(TextCell){start,end,left,(float)x,rtl};
        }
        pending=!pending;
    });
    return valid && !pending;
}

bool text_platform_fonts(TextFonts *fonts, const TextFontData *data, size_t count) {
    if (!count) return true;
    @autoreleasepool {
        NSMutableArray *faces=[NSMutableArray arrayWithCapacity:count];
        for (size_t i=0;i<count;i++) {
            NSData *bytes=[NSData dataWithBytes:data[i].bytes length:data[i].length];
            CTFontDescriptorRef desc=CTFontManagerCreateFontDescriptorFromData((__bridge CFDataRef)bytes);
            if (!desc) return false;
            [faces addObject:CFBridgingRelease(desc)];
            fonts->key=text_hash(fonts->key,data[i].bytes,data[i].length);
        }
        fonts->native=(__bridge_retained void *)faces;
        return true;
    }
}

void text_platform_destroy(TextFonts *fonts) {
    if (fonts->native) CFRelease(fonts->native);
}

static CTFontRef text_create_face(TextRecord *r) {
    NSString *name=[NSString stringWithUTF8String:r->requested_font];
    if (!name) return NULL;
    NSArray *faces=(__bridge NSArray *)r->fonts->native;
    if (!faces) {
        if (!name.length) return CTFontCreateUIFontForLanguage(kCTFontUIFontSystem,r->size,NULL);
        return CTFontCreateWithName((__bridge CFStringRef)name,r->size,NULL);
    }
    CTFontDescriptorRef chosen=(__bridge CTFontDescriptorRef)faces.firstObject;
    if (name.length) {
        for (id face in faces) {
            CTFontDescriptorRef desc=(__bridge CTFontDescriptorRef)face;
            NSString *family=CFBridgingRelease(CTFontDescriptorCopyAttribute(desc,kCTFontNameAttribute));
            if ([name isEqualToString:family]) { chosen=desc; break; }
        }
    }
    NSDictionary *attrs=@{(__bridge NSString *)kCTFontCascadeListAttribute:faces};
    CTFontDescriptorRef desc=CTFontDescriptorCreateCopyWithAttributes(chosen,(__bridge CFDictionaryRef)attrs);
    if (!desc) return NULL;
    CTFontRef font=CTFontCreateWithFontDescriptor(desc,r->size,NULL);
    CFRelease(desc);
    return font;
}

static bool text_runs(TextRecord *r, CTLineRef line, const size_t *offsets, size_t units) {
    CFArrayRef runs=CTLineGetGlyphRuns(line);
    size_t n=(size_t)CFArrayGetCount(runs), count=(size_t)CTLineGetGlyphCount(line);
    if (!n || !count) return true;
    r->runs=calloc(n,sizeof *r->runs);
    r->faces=calloc(n,sizeof *r->faces);
    r->glyphs=calloc(count,sizeof *r->glyphs);
    r->ink=calloc(count,sizeof *r->ink);
    if (!r->runs || !r->faces || !r->glyphs || !r->ink) return false;
    r->line.runs=r->runs;
    size_t offset=0;
    for (size_t i=0;i<n;i++) {
        CTRunRef run=CFArrayGetValueAtIndex(runs,(CFIndex)i);
        CTFontRef font=CFDictionaryGetValue(CTRunGetAttributes(run),kCTFontAttributeName);
        size_t length=(size_t)CTRunGetGlyphCount(run);
        if (!font || length>count-offset) return false;
        NSString *name=CFBridgingRelease(CTFontCopyPostScriptName(font));
        if (!name.UTF8String) return false;
        char *copy=strdup(name.UTF8String);
        if (!copy) return false;
        bool color=(CTFontGetSymbolicTraits(font)&kCTFontColorGlyphsTrait)!=0;
        r->runs[i]=(TextRun){copy,r->glyphs+offset,length,color};
        CGFloat size=CTFontGetSize(font);
        uint64_t hash=text_hash(r->fonts->key,copy,strlen(copy));
        hash=text_hash(hash,&size,sizeof size);
        r->faces[i]=(TextFace){(void *)CFRetain(font),hash,size};
        r->line.run_count++;
        // Bound stack use even on long source lines.
        for (size_t base=0;base<length;) {
            CGGlyph ids[128];
            CGPoint positions[128];
            CFIndex indices[128];
            CGRect bounds[128];
            size_t k=length-base<128 ? length-base : 128;
            CFRange range=CFRangeMake((CFIndex)base,(CFIndex)k);
            CTRunGetGlyphs(run,range,ids);
            CTRunGetPositions(run,range,positions);
            CTRunGetStringIndices(run,range,indices);
            CTFontGetBoundingRectsForGlyphs(font,kCTFontOrientationHorizontal,ids,bounds,(CFIndex)k);
            for (size_t j=0;j<k;j++,offset++) {
                if (indices[j]<0 || (size_t)indices[j]>units) return false;
                r->glyphs[offset]=(TextGlyph){offsets[indices[j]],ids[j],positions[j].x,-positions[j].y};
                CGRect b=bounds[j];
                if (!CGRectIsEmpty(b))
                    r->ink[offset]=(TextInk){b.origin.x,b.origin.y,b.size.width,b.size.height};
            }
            base+=k;
        }
    }
    return offset==count;
}

bool text_platform_shape(TextRecord *r) {
    @autoreleasepool {
        NSString *s=[[NSString alloc] initWithBytes:r->line.string length:r->line.length
                                          encoding:NSUTF8StringEncoding];
        if (!s || [s rangeOfCharacterFromSet:NSCharacterSet.newlineCharacterSet].location!=NSNotFound)
            return false;
        CTFontRef font=text_create_face(r);
        if (!font) return false;
        CGFloat ascent=CTFontGetAscent(font), descent=CTFontGetDescent(font);
        CGFloat leading=CTFontGetLeading(font);
        bool valid=true;
        if (s.length) {
            NSAttributedString *string=[[NSAttributedString alloc] initWithString:s
                attributes:@{(__bridge NSString *)kCTFontAttributeName:(__bridge id)font}];
            CTLineRef line=CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)string);
            size_t *offsets=text_byte_offsets(&r->line,s.length);
            valid=line && offsets && text_cells(r,line,offsets,s.length) && text_runs(r,line,offsets,s.length);
            if (valid) r->line.width=CTLineGetTypographicBounds(line,&ascent,&descent,&leading);
            free(offsets);
            if (line) CFRelease(line);
        }
        CFRelease(font);
        r->line.ascent=ascent;
        r->line.descent=descent;
        r->line.height=ascent+descent+fmax(0,leading);
        return valid;
    }
}

void text_platform_free(TextRecord *r) {
    for (size_t i=0;i<r->line.run_count;i++) {
        CFRelease(r->faces[i].native);
        free((void *)r->runs[i].font);
    }
}

bool text_platform_raster(TextFace face, unsigned glyph, bool color, float scale,
                          float x, float y, unsigned width, unsigned height, unsigned char *pixels) {
    CTFontRef base=face.native;
    CTFontRef font=CTFontCreateCopyWithAttributes(base,CTFontGetSize(base)*scale,NULL,NULL);
    if (!font) return false;
    CGColorSpaceRef rgb=color ? CGColorSpaceCreateWithName(kCGColorSpaceSRGB) : NULL;
    CGBitmapInfo info=color ? (CGBitmapInfo)(kCGBitmapByteOrder32Big|kCGImageAlphaPremultipliedLast)
                            : (CGBitmapInfo)kCGImageAlphaOnly;
    CGContextRef cg=CGBitmapContextCreate(pixels,width,height,8,width*(color?4u:1u),rgb,info);
    if (rgb) CGColorSpaceRelease(rgb);
    if (cg) {
        CGGlyph id=(CGGlyph)glyph;
        CGPoint origin=CGPointMake(x,y);
        CGContextSetGrayFillColor(cg,1,1);
        CGContextSetShouldSmoothFonts(cg,false);
        CGContextSetShouldSubpixelPositionFonts(cg,true);
        CTFontDrawGlyphs(font,&id,&origin,1,cg);
        CGContextRelease(cg);
        // Canvas caches straight RGBA and premultiplies on insertion.
        if (color) for (size_t i=0;i<(size_t)width*height;i++) {
            unsigned char *p=pixels+4*i;
            if (p[3] && p[3]!=255)
                for (int k=0;k<3;k++) p[k]=(unsigned char)((p[k]*255u+p[3]/2u)/p[3]);
        }
    }
    CFRelease(font);
    return cg!=NULL;
}
