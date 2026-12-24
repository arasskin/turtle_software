import {existsSync,readFileSync,readdirSync} from 'node:fs';
import {fileURLToPath} from 'node:url';
import {join} from 'node:path';

export const root=fileURLToPath(new URL('../../build/',import.meta.url));
export const dist=root;
const read=file=>readFileSync(file,'utf8').replaceAll('\r\n','\n');
const maybe=file=>existsSync(file)?read(file):undefined;
const upstream=join(root,'..');
const tests=join(upstream,'c-tests');

// Only the headers used by this test runtime. The wasm32 C2MIR port already
// provides stdint, stdarg, stddef, stdbool, limits and float.
export const headers={
  'stdio.h':`#ifndef TEST_STDIO_H
#define TEST_STDIO_H
#include <stddef.h>
typedef struct test_file FILE;
FILE *test_stdout(void);
#define stdout test_stdout()
int fprintf(FILE*,const char*,...); int putc(int,FILE*);
int printf(const char*,...); int sprintf(char*,const char*,...);
int snprintf(char*,size_t,const char*,...); int putchar(int); int puts(const char*);
#define EOF (-1)
#endif
`,
  'stdlib.h':`
#include <stddef.h>
void exit(int); void abort(void); int atoi(const char*); int abs(int); long labs(long);
void *malloc(size_t); void *realloc(void*,size_t); void *calloc(size_t,size_t); void free(void*);
long strtol(const char*,char**,int); unsigned long strtoul(const char*,char**,int);
double strtod(const char*,char**); void qsort(void*,size_t,size_t,int(*)(const void*,const void*));
#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
`,
  'string.h':`
#include <stddef.h>
size_t strlen(const char*); void *memcpy(void*,const void*,size_t); void *memmove(void*,const void*,size_t);
void *memset(void*,int,size_t); int memcmp(const void*,const void*,size_t); void *memchr(const void*,int,size_t);
int strcmp(const char*,const char*); int strncmp(const char*,const char*,size_t);
char *strchr(const char*,int); char *strcpy(char*,const char*); char *strncpy(char*,const char*,size_t);
char *strcat(char*,const char*); char *strstr(const char*,const char*);
`,
  'assert.h':'void abort(void);\n#define assert(x) ((x) ? (void)0 : abort())\n',
  'ctype.h':'int tolower(int); int toupper(int); int isalnum(int); int isprint(int);\n',
  'math.h':`double fabs(double); float fabsf(float); double sqrt(double); float sqrtf(float);
double floor(double); double ceil(double); double sin(double); double cos(double);
double pow(double,double); double fmod(double,double); double ldexp(double,int); float ldexpf(float,int);
#define NAN (0.0f/0.0f)
#define INFINITY (1.0f/0.0f)
#define HUGE_VAL ((double)INFINITY)
#define HUGE_VALF INFINITY
#define HUGE_VALL ((long double)INFINITY)
`,
  'inttypes.h':'#include <stdint.h>\n#define PRIu64 "llu"\n#define PRId64 "lld"\n#define PRIx64 "llx"\n',
  'header.h':read(join(tests,'lacc/header.h')),
  'hello.c':read(join(tests,'lacc/hello.c')),
  '20040629-1.c':read(join(tests,'gcc/20040629-1.c'))
};

export function* corpus() {
  for (const dir of ['mir','havoc','new','andrewchambers_c','gcc','lacc','mir-tests']) {
    const folder=dir==='mir-tests'?join(upstream,dir):join(tests,dir);
    const suffix=dir==='mir'||dir==='mir-tests'?'.mir':'.c';
    for (const name of readdirSync(folder).sort()) {
      if (!name.endsWith(suffix) || name.startsWith('add-')) continue;
      const path=join(folder,name), base=path.slice(0,-suffix.length);
      const data=readFileSync(path),source=data.toString();
      const bytes=Buffer.from(source).equals(data)?undefined:[...data];
      const status=maybe(path+'.expectrc');
      const opt=maybe(path+'.opt')?.trim();
      let skip;
      if ((maybe(path+'.mach') && !maybe(path+'.mach').includes('wasm32')) ||
          maybe(path+'.nomach')?.includes('wasm32') || maybe(path+'.disable')?.includes('wasm32'))
        skip='platform';
      if (opt && !opt.includes('-ei')) skip='upstream-mode';
      if (existsSync(join(folder,'add-'+name)) || existsSync(join(folder,'add-'+name.slice(0,-2)+'.mir')))
        skip='multi-module';
      if (dir==='mir-tests' && !/^\s*main\s*:/m.test(source)) skip='no-main';
      yield {id:dir+'/'+name,source,bytes,raw:suffix==='.mir',skip,
        expected:dir==='mir-tests'?undefined:Number(status??0),
        negative:['new','havoc'].includes(dir)&&Number(status)===1 || ['issue223.mir','unknown-ret-type.mir'].includes(name),
        stdout:maybe(path+'.expect')??maybe(base+'.expect'),
        stderr:maybe(path+'.stderr-expect')??maybe(base+'.stderr-expect')};
    }
  }
}

// Reduced controls for the disagreements in the unmodified suite. Inspect
// bitfield values rather than padding, and pass correctly typed varargs.
export function regression() {
  const cases=[
    {id:'control/bitfields.c',expected:0,stdout:'3 3 0\n',source:`
#include <stdio.h>
struct Fields { signed char a:4; signed long b:4; signed int c:10; };
static void update(struct Fields p) {
  struct Fields q={0};
  q.b=p.a;
  q.a=q.b;
  printf("%d %d %d\\n",q.a,q.b,q.c);
}
int main(void) { update((struct Fields){3,2,18}); return 0; }
`},
    {id:'control/variadic.c',expected:0,stdout:'4294967295 4294967295 1.25 %Lf +1.25 17\n',source:`
#include <stdio.h>
int main(void) {
  long double x=1.25L;
  printf("%u %lld %.2f %%Lf %+.2Lf %d\\n",4294967295u,4294967295LL,(double)x,x,17);
  return 0;
}
`},
    {id:'control/observations.c',expected:23,stdout:'1 8 15 22 29 36 43 50 \n',source:`
#include <stdio.h>
static unsigned char bytes[8];
static unsigned count;
static void write_byte(unsigned i) { bytes[count++]=(unsigned char)(i*7+1); }
static void (*emit)(unsigned)=write_byte;
int main(void) {
  for (unsigned i=0;i<8;i++) emit(i);
  for (unsigned i=0;i<count;i++) printf("%d ",bytes[i]);
  puts("");
  return count+bytes[2];
}
`},
  ];
  cases.push({id:'control/isolation.c',expected:42,isolation:true,source:`
static int value=41;
static int bump(void) { return ++value; }
static int (*fn)(void)=bump;
int *address(void) { return &value; }
int current(void) { return value; }
int main(void) { return fn(); }
`});
  cases.push({id:'control/old-style.c',expected:1,source:`
static double scale(double x,int n) { return x*n; }
static int seven(void) { return 7; }
int main(void) {
  double (*f)()=scale;
  int (*g)()=seven;
  unsigned char n=4;
  return f(1.25f,n)==5 && g()==7;
}
`});
  cases.push({id:'control/decimal.c',expected:1,source:`
int main(void) {
  return sizeof(4294967295)==8 && sizeof(4294967295L)==8 &&
    sizeof(4294967295UL)==4 && sizeof(0xffffffff)==4;
}
`});
  cases.push({id:'control/partial.c',expected:1,source:`
struct S { signed char a:4; signed long b:4; signed int c:10; };
static int field(int n) {
  struct S s={3,-2L};
  if (n) s.c=n;
  return s.a==3 && s.b==-2 && s.c==n;
}
int main(void) { return field(111) && field(0); }
`});
  const ids=['mir/issue423.mir','mir/issue470.mir','mir/addr-1.mir','mir/addr-2.mir',
    'mir/addr-3.mir','mir/lref-3.mir','mir/lref-4.mir','mir/lref-5.mir','new/issue354.c'];
  for (const job of corpus()) {
    if (!ids.includes(job.id)) continue;
    if (job.id.startsWith('mir/lref-')) job.rejectLabel=true;
    cases.push(job);
  }
  if (cases.length!==ids.length+7) throw Error('Missing pinned regression fixtures');
  return cases;
}
