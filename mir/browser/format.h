// C2MIR's wasm32 long double is binary64. Emscripten's libc expects a
// 16-byte slot for %Lf. Keep guest argument layout intact and let libc read
// a double for each L floating conversion. Preserve literal %% and flags.
#ifndef MIR_BROWSER_FORMAT_H
#define MIR_BROWSER_FORMAT_H
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *mir_format(const char *fmt) {
  char *out=malloc(strlen(fmt)+1);
  if (!out) return NULL;
  char *p=out;
  while (*fmt) {
    if ((*p++=*fmt++)!='%') continue;
    if (*fmt=='%') { *p++=*fmt++; continue; }
    while (*fmt && strchr("0123456789$-+ #0'.*",*fmt)) *p++=*fmt++;
    if (fmt[0]=='L' && fmt[1] && strchr("aAeEfFgG",fmt[1])) fmt++;
  }
  *p=0;
  return out;
}
static int mir_vfprintf(FILE *file,const char *fmt,va_list ap) {
  char *copy=mir_format(fmt);
  if (!copy) return -1;
  int n=vfprintf(file,copy,ap);
  free(copy);
  return n;
}
static int mir_vprintf(const char *fmt,va_list ap) { return mir_vfprintf(stdout,fmt,ap); }
static int mir_vsnprintf(char *dst,size_t size,const char *fmt,va_list ap) {
  char *copy=mir_format(fmt);
  if (!copy) return -1;
  int n=vsnprintf(dst,size,copy,ap);
  free(copy);
  return n;
}
static int mir_snprintf(char *dst,size_t size,const char *fmt,...) {
  va_list ap;
  va_start(ap,fmt);
  int n=mir_vsnprintf(dst,size,fmt,ap);
  va_end(ap);
  return n;
}
static int mir_sprintf(char *dst,const char *fmt,...) {
  va_list ap;
  va_start(ap,fmt);
  int n=mir_vsnprintf(dst,0x7fffffff,fmt,ap);
  va_end(ap);
  return n;
}
static int mir_printf(const char *fmt,...) {
  va_list ap;
  va_start(ap,fmt);
  int n=mir_vprintf(fmt,ap);
  va_end(ap);
  return n;
}
static int mir_fprintf(FILE *file,const char *fmt,...) {
  va_list ap;
  va_start(ap,fmt);
  int n=mir_vfprintf(file,fmt,ap);
  va_end(ap);
  return n;
}
#endif
