#include "../format.h"
#include <ctype.h>
EM_JS(void, stop_test, (int status), { throw {testExit:status}; });
EM_JS(void, test_abort, (void), { throw Error("guest abort"); });
EM_JS(void, unbound, (const char *s), { Module.unbound.push(UTF8ToString(s)); });
static void test_exit(int status) { fflush(NULL); stop_test(status); }
static FILE *test_stdout(void) { return stdout; }
static void *test_mempcpy(void *d,const void *s,size_t n) {
  return (char *)memcpy(d,s,n)+n;
}
static void *test_import(const char *name) {
  if (!strcmp(name,"test_stdout")) return test_stdout;
  if (!strcmp(name,"mempcpy")) return test_mempcpy;
  if (!strcmp(name,"exit") || !strcmp(name,"_Exit")) return test_exit;
  if (!strcmp(name,"abort")) return test_abort;
#define LIB(sym) if (!strcmp(name,#sym)) return sym
#define FORMAT(sym) if (!strcmp(name,#sym)) return mir_##sym
  FORMAT(printf); FORMAT(sprintf); FORMAT(fprintf); FORMAT(snprintf);
  FORMAT(vprintf); FORMAT(vsnprintf); FORMAT(vfprintf);
#undef FORMAT
  LIB(puts); LIB(putchar);
  LIB(atoi); LIB(abs); LIB(labs); LIB(strtol); LIB(strtoul); LIB(strtod);
  LIB(malloc); LIB(calloc); LIB(realloc); LIB(free); LIB(qsort);
  LIB(memcmp); LIB(memmove); LIB(memchr); LIB(strcmp); LIB(strncmp); LIB(strchr);
  LIB(strcpy); LIB(strncpy); LIB(strcat); LIB(strstr);
  LIB(fabsf); LIB(sqrt); LIB(sqrtf); LIB(pow); LIB(floor); LIB(ceil);
  LIB(sin); LIB(cos); LIB(fmod); LIB(tolower); LIB(toupper);
  LIB(isalnum); LIB(isprint); LIB(putc);
  LIB(strlen); LIB(fabs); LIB(fminf); LIB(fmaxf); LIB(memcpy); LIB(memset);
#undef LIB
  unbound(name);
  return test_abort;
}

static char arg0[]="test";
static char *args[]={arg0,NULL};
EMSCRIPTEN_KEEPALIVE unsigned test_args(void) { return (uintptr_t)args; }
EMSCRIPTEN_KEEPALIVE void flush_test(void) { fflush(NULL); }
