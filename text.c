#include "text_internal.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

struct TextSystem {
    TextFonts *fonts;
    TextRecord **buckets;
    size_t capacity, count;
};

uint64_t text_hash(uint64_t hash, const void *bytes, size_t length) {
    const unsigned char *p=bytes;
    while (length--) hash=(hash ^ *p++)*UINT64_C(1099511628211);
    return hash;
}

static bool text_grow(TextSystem *s) {
    size_t n=s->capacity ? s->capacity*2 : 64;
    if (n<=s->capacity) return false;
    TextRecord **buckets=calloc(n,sizeof *buckets);
    if (!buckets) return false;
    for (size_t i=0;i<s->capacity;i++) {
        for (TextRecord *r=s->buckets[i], *next; r; r=next) {
            next=r->next;
            size_t slot=r->hash&(n-1);
            r->next=buckets[slot];
            buckets[slot]=r;
        }
    }
    free(s->buckets);
    s->buckets=buckets;
    s->capacity=n;
    return true;
}

static void text_fonts_release(TextFonts *fonts) {
    if (fonts && !--fonts->refs) {
        text_platform_destroy(fonts);
        free(fonts);
    }
}

TextSystem *text_create(void) {
    return text_create_with_fonts(NULL,0);
}

TextSystem *text_create_with_fonts(const TextFontData *data, size_t count) {
    if (count && !data) return NULL;
    for (size_t i=0;i<count;i++)
        if (!data[i].bytes || !data[i].length || data[i].length>INT32_MAX) return NULL;
    TextSystem *s=calloc(1,sizeof *s);
    if (!s) return NULL;
    s->fonts=calloc(1,sizeof *s->fonts);
    if (s->fonts) {
        s->fonts->refs=1;
        s->fonts->key=UINT64_C(14695981039346656037);
        if (text_platform_fonts(s->fonts,data,count) && text_grow(s)) return s;
    }
    text_destroy(s);
    return NULL;
}

const TextLine *text_retain(const TextLine *line) {
    if (line) ++((TextRecord *)line)->refs;
    return line;
}

void text_release(const TextLine *line) {
    TextRecord *r=(TextRecord *)line;
    if (!r || --r->refs) return;
    text_platform_free(r);
    text_fonts_release(r->fonts);
    free(r->cells);
    free(r->runs);
    free(r->faces);
    free(r->glyphs);
    free(r->ink);
    free(r);
}

// Both frame generations share one index. Retained entries can outlive it.
static void text_sweep(TextSystem *s, bool all) {
    for (size_t i=0;i<s->capacity;i++) {
        TextRecord **slot=&s->buckets[i];
        while (*slot) {
            TextRecord *r=*slot;
            if (!all && r->used) {
                r->used=false;
                slot=&r->next;
            } else {
                *slot=r->next;
                r->next=NULL;
                --s->count;
                text_release(&r->line);
            }
        }
    }
}

void text_end_frame(TextSystem *s) {
    if (s) text_sweep(s,false);
}

void text_destroy(TextSystem *s) {
    if (!s) return;
    text_sweep(s,true);
    text_fonts_release(s->fonts);
    free(s->buckets);
    free(s);
}

const TextLine *text_shape(TextSystem *s, TextStyle style) {
    if (!s || !style.string || !isfinite(style.size) || style.size<=0) return NULL;
    const char *font=style.font ? style.font : "";
    size_t n=style.length ? style.length : strlen(style.string), m=strlen(font);
    if (n>INT32_MAX || m>INT32_MAX || n>SIZE_MAX-sizeof(TextRecord)-m-2 ||
        memchr(style.string,'\n',n) || memchr(style.string,'\r',n)) return NULL;
    uint64_t hash=text_hash(UINT64_C(14695981039346656037),font,m+1);
    hash=text_hash(hash,&style.size,sizeof style.size);
    hash=text_hash(hash,style.string,n);
    for (TextRecord *r=s->buckets[hash&(s->capacity-1)];r;r=r->next) {
        if (hash==r->hash && n==r->line.length && style.size==r->size &&
            !strcmp(font,r->requested_font) && !memcmp(style.string,r->line.string,n)) {
            r->used=true;
            return &r->line;
        }
    }
    if (s->count>=s->capacity && !text_grow(s)) return NULL;
    TextRecord *r=calloc(1,sizeof *r+n+m+2);
    if (!r) return NULL;
    r->refs=1;
    r->fonts=s->fonts;
    ++r->fonts->refs;
    r->used=true;
    r->hash=hash;
    r->size=style.size;
    memcpy(r->bytes,style.string,n);
    memcpy(r->bytes+n+1,font,m+1);
    r->line.string=r->bytes;
    r->line.length=n;
    r->requested_font=r->bytes+n+1;
    if (!text_platform_shape(r)) {
        text_release(&r->line);
        return NULL;
    }
    size_t slot=hash&(s->capacity-1);
    r->next=s->buckets[slot];
    s->buckets[slot]=r;
    ++s->count;
    return &r->line;
}

TextHit text_hit_at(const TextLine *line, float x) {
    const TextRecord *r=(const TextRecord *)line;
    if (!r || !r->cell_count) return (TextHit){0};
    size_t lo=0, hi=r->cell_count-1;
    while (lo<hi) {
        size_t mid=lo+(hi-lo)/2;
        if (x<r->cells[mid].right) hi=mid;
        else lo=mid+1;
    }
    TextCell c=r->cells[lo];
    bool right=x>=(c.left+c.right)*0.5f;
    return (TextHit){right!=c.rtl ? c.end : c.start,right ? c.right : c.left};
}

size_t text_index_at(const TextLine *line, float x) {
    return text_hit_at(line,x).index;
}

float text_position_at(const TextLine *line, size_t index) {
    const TextRecord *r=(const TextRecord *)line;
    if (!r || !r->cell_count) return 0;
    if (index>line->length) index=line->length;
    float trailing=0;
    for (size_t i=0;i<r->cell_count;i++) {
        TextCell c=r->cells[i];
        if (index>=c.start && index<c.end) return c.rtl ? c.right : c.left;
        if (index==c.end) trailing=c.rtl ? c.left : c.right;
    }
    return trailing;
}

size_t text_selection(const TextLine *line, size_t start, size_t end,
                      TextSpan *spans, size_t capacity) {
    const TextRecord *r=(const TextRecord *)line;
    if (!r || start==end) return 0;
    if (start>end) { size_t tmp=start; start=end; end=tmp; }
    size_t count=0;
    bool open=false;
    for (size_t i=0;i<r->cell_count;i++) {
        TextCell c=r->cells[i];
        if (c.end<=start || c.start>=end) { open=false; continue; }
        if (c.right<=c.left) continue;
        if (!open) {
            if (spans && count<capacity) spans[count]=(TextSpan){c.left,0};
            ++count;
            open=true;
        }
        if (spans && count<=capacity) spans[count-1].width=c.right-spans[count-1].x;
    }
    return count;
}
