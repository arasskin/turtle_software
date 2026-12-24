// Test-only entry points. Use the same MIR loader, interpreter and emitter
// as the demo, but invoke upstream 'main' without rewriting the test source.
#include "../compiler.h"
#include "imports.h"
// Test-only handles make object identity and non-interference observable.
EM_JS(void, expose_test_handles, (void), {
  Module.compilerMemory=wasmMemory;
  Module.compilerTable=wasmTable;
});
EM_JS(void, record_arg, (int wide), { Module.wide.push(wide); });

EM_JS(void, record_op, (const char *s), { Module.ops.push(UTF8ToString(s)); });

struct input { const unsigned char *p; unsigned n; };
static int next_byte(void *data) {
  struct input *s=data;
  if (!s->n) return EOF;
  s->n--;
  return *s->p++;
}
EMSCRIPTEN_KEEPALIVE int prepare_test(const char *src,unsigned size,const char *file,int raw,int compiled) {
  close_program();
  expose_test_handles();
  ctx=MIR_init();

  if (raw) {
    MIR_scan_string(ctx,src);
  } else {
    c2mir_init(ctx);
    const char *dirs[]={"/sdk"};
    struct c2mir_options opts={.message_file=stderr,.include_dirs=dirs,.include_dirs_num=1};
    struct input s={(const unsigned char *)src,size};
    int ok=c2mir_compile(ctx,&opts,next_byte,&s,file,NULL);
    c2mir_finish(ctx);
    if (!ok) return -1;
  }
  MIR_module_t m=DLIST_HEAD(MIR_module_t,*MIR_get_module_list(ctx));
  if (!m) return -1;
  if (DLIST_NEXT(MIR_module_t,m)) return -2;
  ITEMS(m,i) {
    if (i->item_type==MIR_func_item && !strcmp(i->u.func->name,"main")) probe=i;
  }
  if (!probe) return -3;
  MIR_func_t f=probe->u.func;
  if (f->nargs>3 || f->nres>1) return -4;
  for (unsigned j=0;j<f->nargs;j++) {
    MIR_type_t t=VARR_GET(MIR_var_t,f->vars,j).type;
    record_arg(t==MIR_T_I64 || t==MIR_T_U64);
  }
  MIR_load_module(ctx,m);
  MIR_link(ctx,compiled ? reserved_slot : MIR_set_interp_interface,test_import);
  unsigned char seen[MIR_INSN_BOUND]={0};
  ITEMS(m,i) if (i->item_type==MIR_func_item) {
    INSNS(i->u.func,insn) seen[insn->code]=1;
  }
  for (int i=0;i<MIR_INSN_BOUND;i++) if (seen[i]) record_op(MIR_insn_name(ctx,i));
  return 0;
}
EMSCRIPTEN_KEEPALIVE int run_test(void) {
  MIR_val_t result={0}, argv[]={{.i=1},{.u=(uintptr_t)args},{.u=(uintptr_t)(args+1)}};
  MIR_interp_arr(ctx,probe,&result,probe->u.func->nargs,argv);
  return probe->u.func->nres ? (int)result.i : 0;
}
