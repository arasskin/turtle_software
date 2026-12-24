// Wasm32 backend for linked C2MIR modules. Included by browser/compiler.h.
// Preserve numeric addresses while transferring only guest sections and named
// imports. Compiler memory and its function table never enter the output.
enum { I32=0x7f, I64=0x7e, F32=0x7d, F64=0x7c, STACK_BYTES=1024*1024 };
#define ITEMS(m,i) for (MIR_item_t i=DLIST_HEAD(MIR_item_t,(m)->items); i; i=DLIST_NEXT(MIR_item_t,i))
#define INSNS(f,i) for (MIR_insn_t i=DLIST_HEAD(MIR_insn_t,(f)->insns); i; i=DLIST_NEXT(MIR_insn_t,i))
static unsigned char *arena;
struct annotation { void **field, *previous; };
static struct {
  unsigned char *bytes;
  unsigned len, cap;
  MIR_func_t fn;
  MIR_insn_t insn;
  unsigned saved, frame, pc, temp, labels, block, spill_size;
  unsigned *slot;
  struct annotation *annotations;
  unsigned count, capacity;
  int failed;
} gen;

// An already running interpreter owns these auxiliary fields. Borrow them
// only during emission, even when an instruction is rejected.
static void annotate(void **field,unsigned index) {
  if (gen.count==gen.capacity) {
    gen.capacity=gen.capacity ? gen.capacity*2 : 128;
    gen.annotations=realloc(gen.annotations,gen.capacity*sizeof *gen.annotations);
    if (!gen.annotations) abort();
  }
  gen.annotations[gen.count++]=(struct annotation){field,*field};
  *field=(void *)(uintptr_t)index;
}

static void reject(const char *reason) {
  if (!gen.failed)
    fprintf(stderr,"Wasm backend in %s (%s): %s\n",gen.fn ? gen.fn->name : "module",
            gen.insn ? MIR_insn_name(ctx,gen.insn->code) : "signature",reason);
  gen.failed=1;
}
static void byte(unsigned x) {
  if (gen.len==gen.cap) {
    gen.cap=gen.cap ? 2*gen.cap : 4096;
    gen.bytes=realloc(gen.bytes,gen.cap);
    if (!gen.bytes) abort();
  }
  gen.bytes[gen.len++]=x;
}
static void uleb(unsigned x) {
  while (x>=128) { byte(x|128); x>>=7; }
  byte(x);
}
static void sleb(int64_t x) {
  while (x < -64 || x > 63) { byte(x|128); x>>=7; }
  byte(x&127);
}
static void op(unsigned opcode,unsigned index) { byte(opcode); uleb(index); }
static void i32(int32_t n) { byte(0x41); sleb(n); }
static void i64(int64_t n) { byte(0x42); sleb(n); }
static void get(unsigned n) { op(0x20,n); }
static void set(unsigned n) { op(0x21,n); }
static void sp(void) { op(0x23,0); }
static void set_sp(void) { op(0x24,0); }
static void raw(const void *p,unsigned n) {
  const unsigned char *s=p;
  while (n--) byte(*s++);
}
static void name(const char *s) { uleb(strlen(s)); raw(s,strlen(s)); }
// Wasm permits padded unsigned LEBs, so sections can be built in place.
static unsigned reserve_size(void) {
  unsigned start=gen.len;
  for (int i=0;i<5;i++) byte(0);
  return start;
}
static void finish_size(unsigned start) {
  unsigned n=gen.len-start-5;
  for (int i=0;i<4;i++,n>>=7) gen.bytes[start+i]=n|128;
  gen.bytes[start+4]=n;
}

static unsigned abi(MIR_type_t t) {
  switch(t) {
    case MIR_T_I64: case MIR_T_U64: return I64;
    case MIR_T_F: return F32;
    case MIR_T_D: return F64;
    case MIR_T_LD: reject("long double"); return F64;
    default: return I32;
  }
}
static void signature(unsigned n,MIR_var_t *args,unsigned results,MIR_type_t *types,int variadic) {
  if (variadic || results>1) reject("unsupported calling convention");
  op(0x60,n);
  for (unsigned j=0;j<n;j++) byte(abi(args[j].type));
  uleb(results);
  if (results) byte(abi(types[0]));
}
static void widen(MIR_type_t t) {
  if (abi(t)!=I32) return;
  if (t==MIR_T_I8) byte(0xc0);
  if (t==MIR_T_I16) byte(0xc1);
  byte(t==MIR_T_I8 || t==MIR_T_I16 || t==MIR_T_I32 ? 0xac : 0xad);
  if (t==MIR_T_U8 || t==MIR_T_U16) { i64(t==MIR_T_U8 ? 255 : 65535); byte(0x83); }
}
static unsigned align16(unsigned n) { return (n+15)&~15u; }
// Consume a byte count. Check before subtracting to avoid unsigned wraparound.
static void allocate(void) {
  op(0x22,gen.temp); sp(); i32((uintptr_t)arena); byte(0x6b); byte(0x4b);
  byte(0x04); byte(0x40); byte(0); byte(0x0b);
  sp(); get(gen.temp); byte(0x6b); i32(-16); byte(0x71); set_sp();
}
static void frame_address(unsigned offset) {
  get(gen.frame);
  if (offset) { i32(offset); byte(0x6a); }
}
static void memory_op(MIR_type_t t,int store) {
  static const unsigned char loads[]={0x30,0x31,0x32,0x33,0x34,0x35,0x29,0x29,0x2a,0x2b};
  static const unsigned char stores[]={0x3c,0x3c,0x3d,0x3d,0x3e,0x3e,0x37,0x37,0x38,0x39};
  if (t==MIR_T_P) t=MIR_T_U32;
  if ((unsigned)t>=sizeof loads) { reject("unsupported memory type"); return; }
  byte(store?stores[t]:loads[t]); byte(0); byte(0);
}
// MIR uses full-width integer registers even for narrow C locals. When a
// register has its address taken, its stack slot is the authoritative value.
static MIR_type_t regtype(unsigned r) {
  MIR_type_t t=VARR_GET(MIR_var_t,gen.fn->vars,r-1).type;
  return MIR_fp_type_p(t)?t:MIR_T_I64;
}
static void read_reg(unsigned r) {
  if (!gen.slot[r]) get(gen.temp+r);
  else { frame_address(gen.slot[r]-1); memory_op(regtype(r),0); }
}
static void write_reg(unsigned r) {
  set(gen.temp+r);
  if (gen.slot[r]) {
    frame_address(gen.slot[r]-1); get(gen.temp+r); memory_op(regtype(r),1);
  }
}
static void address(MIR_mem_t m) {
  if (m.base) { read_reg(m.base); byte(0xa7); }
  else i32(0);
  if (m.index) {
    read_reg(m.index); byte(0xa7); i32(m.scale); byte(0x6c); byte(0x6a);
  }
  if (m.disp && !MIR_all_blk_type_p(m.type)) { i32(m.disp); byte(0x6a); }
}
static void value(MIR_op_t v) {
  switch(v.mode) {
    case MIR_OP_REG: read_reg(v.u.reg); break;
    case MIR_OP_INT: i64(v.u.i); break;
    case MIR_OP_UINT: i64(v.u.u); break;
    case MIR_OP_FLOAT: byte(0x43); raw(&v.u.f,4); break;
    case MIR_OP_DOUBLE: byte(0x44); raw(&v.u.d,8); break;
    case MIR_OP_REF: i64((uintptr_t)v.u.ref->addr); break;
    case MIR_OP_MEM: address(v.u.mem); memory_op(v.u.mem.type,0); break;
    default: reject("unsupported operand");
  }
}
static void narrow(MIR_op_t v) { value(v); byte(0xa7); }
static void put(MIR_op_t dst) {
  if (dst.mode!=MIR_OP_REG) reject("expected register destination");
  else write_reg(dst.u.reg);
}
static void call(MIR_insn_t insn) {
  MIR_op_t *o=insn->ops;
  MIR_item_t proto=o[0].u.ref;
  MIR_proto_t p=proto->u.proto;
  if (p->vararg_p) { reject("unlowered variadic call"); return; }
  unsigned argc=VARR_LENGTH(MIR_var_t,p->args), scratch=gen.spill_size;
  if (insn->nops!=argc+2+p->nres) { reject("call arity"); return; }
  for (unsigned j=0;j<argc;j++) {
    MIR_op_t a=o[2+p->nres+j];
    MIR_var_t param=VARR_GET(MIR_var_t,p->args,j);
    if (MIR_all_blk_type_p(param.type)) {
      if (a.mode!=MIR_OP_MEM || a.u.mem.disp!=param.size) { reject("block argument"); return; }
      if (param.type==MIR_T_RBLK) { address(a.u.mem); continue; }
      // Pass a private copy. The callee may mutate its argument.
      frame_address(scratch); address(a.u.mem); i32(param.size);
      byte(0xfc); byte(10); byte(0); byte(0);
      frame_address(scratch); scratch+=align16(param.size);
    } else if (abi(param.type)==I32) narrow(a);
    else value(a);
  }
  if (o[1].mode==MIR_OP_REF && o[1].u.ref->item_type==MIR_func_item)
    op(0x10,(uintptr_t)o[1].u.ref->data);
  else {
    narrow(o[1]); op(0x11,(uintptr_t)proto->data); byte(0);
  }
  if (p->nres) { widen(p->res_types[0]); put(o[2]); }
}

// Forward jumps leave nested blocks directly. Back edges set a label index
// and return to the loop's br_table, so non-structured C flow also works.
static unsigned target(MIR_op_t o) { return (uintptr_t)o.u.label->data; }
static void branch(MIR_op_t label,int conditional) {
  unsigned t=target(label);
  if (t>gen.block) op(conditional?0x0d:0x0c,t-gen.block-1);
  else {
    i32(t); set(gen.pc);
    op(conditional?0x0d:0x0c,gen.labels-gen.block);
  }
}
// Wasm opcodes. Short integer operands are truncated before execution.
#define INT_OP(m,w,s) [MIR_##m]=w,[MIR_##m##S]=s
#define REAL_OP(m,f,d) [MIR_F##m]=f,[MIR_D##m]=d
#define CMP(m,w,s,f,d) INT_OP(m,w,s),INT_OP(B##m,w,s),REAL_OP(m,f,d),REAL_OP(B##m,f,d)
#define UCMP(m,w,s) INT_OP(U##m,w,s),INT_OP(UB##m,w,s)
static const unsigned char binary[MIR_INSN_BOUND]={
  INT_OP(ADD,0x7c,0x6a), INT_OP(SUB,0x7d,0x6b), INT_OP(MUL,0x7e,0x6c),
  INT_OP(DIV,0x7f,0x6d), INT_OP(UDIV,0x80,0x6e), INT_OP(MOD,0x81,0x6f),
  INT_OP(UMOD,0x82,0x70),INT_OP(AND,0x83,0x71), INT_OP(OR,0x84,0x72),
  INT_OP(XOR,0x85,0x73), INT_OP(LSH,0x86,0x74), INT_OP(RSH,0x87,0x75),
  INT_OP(URSH,0x88,0x76),
  REAL_OP(ADD,0x92,0xa0), REAL_OP(SUB,0x93,0xa1),
  REAL_OP(MUL,0x94,0xa2), REAL_OP(DIV,0x95,0xa3),
  CMP(EQ,0x51,0x46,0x5b,0x61), CMP(NE,0x52,0x47,0x5c,0x62),
  CMP(LT,0x53,0x48,0x5d,0x63), UCMP(LT,0x54,0x49),
  CMP(GT,0x55,0x4a,0x5e,0x64), UCMP(GT,0x56,0x4b),
  CMP(LE,0x57,0x4c,0x5f,0x65), UCMP(LE,0x58,0x4d),
  CMP(GE,0x59,0x4e,0x60,0x66), UCMP(GE,0x5a,0x4f)
};
static const unsigned char unary[MIR_INSN_BOUND]={
  [MIR_EXT8]=0xc2,[MIR_EXT16]=0xc3,[MIR_EXT32]=0xc4,
  [MIR_I2F]=0xb4,[MIR_UI2F]=0xb5,[MIR_I2D]=0xb9,[MIR_UI2D]=0xba,
  [MIR_F2I]=0xae,[MIR_D2I]=0xb0,[MIR_D2F]=0xb6,[MIR_F2D]=0xbb,
  [MIR_FNEG]=0x8c,[MIR_DNEG]=0x9a
};
static void instruction(MIR_insn_t insn) {
  gen.insn=insn;
  MIR_op_t *o=insn->ops;
  unsigned c=insn->code;
  if (binary[c]) {
    unsigned code=binary[c];
    int small=(code>=0x46 && code<=0x4f) || (code>=0x6a && code<=0x76);
    if (small) { narrow(o[1]); narrow(o[2]); }
    else { value(o[1]); value(o[2]); }
    byte(code);
    if (o[0].mode==MIR_OP_LABEL) { branch(o[0],1); return; }
    if (code<=0x66 || c==MIR_UDIVS || c==MIR_UMODS || c==MIR_URSHS) byte(0xad);
    else if (small) byte(0xac);
    put(o[0]); return;
  }
  if (unary[c]) { value(o[1]); byte(unary[c]); put(o[0]); return; }
  switch(c) {
    case MIR_MOV: case MIR_FMOV: case MIR_DMOV:
      if (o[0].mode==MIR_OP_MEM) {
        address(o[0].u.mem); value(o[1]); memory_op(o[0].u.mem.type,1); return;
      }
      value(o[1]); break;
    case MIR_UEXT8: case MIR_UEXT16:
      value(o[1]); i64(c==MIR_UEXT8 ? 255 : 65535); byte(0x83); break;
    case MIR_UEXT32: narrow(o[1]); byte(0xad); break;
    case MIR_NEG: i64(0); value(o[1]); byte(0x7d); break;
    case MIR_NEGS: i32(0); narrow(o[1]); byte(0x6b); byte(0xac); break;
    case MIR_ADDR: case MIR_ADDR8: case MIR_ADDR16: case MIR_ADDR32:
      frame_address(gen.slot[o[1].u.reg]-1); byte(0xad); break;
    case MIR_ALLOCA: narrow(o[1]); allocate(); sp(); byte(0xad); break;
    case MIR_BSTART: sp(); byte(0xad); break;
    case MIR_BEND: narrow(o[0]); set_sp(); return;
    case MIR_CALL: case MIR_INLINE: call(insn); return;
    case MIR_RET:
      get(gen.saved); set_sp();
      if (insn->nops) {
        value(o[0]);
        if (abi(gen.fn->res_types[0])==I32) byte(0xa7);
      }
      byte(0x0f); return;
    case MIR_LABEL: byte(0x0b); gen.block++; return;
    case MIR_JMP: branch(o[0],0); return;
    case MIR_BT: case MIR_BF: case MIR_BTS: case MIR_BFS:
      if (c==MIR_BTS || c==MIR_BFS) { narrow(o[1]); byte(0x45); }
      else { value(o[1]); byte(0x50); }
      if (c==MIR_BT || c==MIR_BTS) byte(0x45);
      branch(o[0],1); return;
    case MIR_SWITCH:
      narrow(o[0]); set(gen.temp);
      for (unsigned k=1;k<insn->nops;k++) {
        get(gen.temp); i32(k-1); byte(0x46); branch(o[k],1);
      }
      byte(0); return;
    default: reject("unsupported instruction"); return;
  }
  put(o[0]);
}

static void body(MIR_func_t f) {
  gen.fn=f; gen.insn=NULL;
  if (f->global_vars) { reject("global registers"); return; }
  unsigned start=reserve_size(), regs=VARR_LENGTH(MIR_var_t,f->vars), scratch=0;
  gen.saved=f->nargs; gen.frame=gen.saved+1; gen.pc=gen.frame+1; gen.temp=gen.pc+1;
  gen.slot=calloc(regs+1,sizeof(unsigned));
  gen.block=gen.labels=gen.spill_size=0;
  INSNS(f,i) {
    if (i->code==MIR_LABEL) annotate(&i->data,++gen.labels);
    if (i->code>=MIR_ADDR && i->code<=MIR_ADDR32) {
      unsigned r=i->ops[1].u.reg;
      if (!gen.slot[r]) { gen.slot[r]=gen.spill_size+1; gen.spill_size+=8; }
    }
    if (i->code==MIR_CALL || i->code==MIR_INLINE) {
      unsigned needed=0;
      for (unsigned k=2;k<i->nops;k++) {
        MIR_op_t a=i->ops[k];
        if (a.mode==MIR_OP_MEM && MIR_blk_type_p(a.u.mem.type))
          needed+=align16(a.u.mem.disp);
      }
      if (needed>scratch) scratch=needed;
    }
  }
  gen.spill_size=align16(gen.spill_size);
  uleb(regs+1); uleb(4); byte(I32);
  for (unsigned r=1;r<=regs;r++) { uleb(1); byte(abi(regtype(r))); }
  sp(); set(gen.saved);
  if (gen.spill_size+scratch) {
    i32(gen.spill_size+scratch); allocate(); sp(); set(gen.frame);
  }
  for (unsigned j=0;j<f->nargs;j++) {
    MIR_var_t arg=VARR_GET(MIR_var_t,f->vars,j);
    get(j); widen(arg.type); write_reg(j+1);
  }
  if (gen.labels) {
    byte(0x03); byte(0x40);
    for (unsigned k=0;k<=gen.labels;k++) { byte(0x02); byte(0x40); }
    get(gen.pc); op(0x0e,gen.labels+1);
    for (unsigned k=0;k<=gen.labels;k++) uleb(k);
    uleb(0); byte(0x0b);
  }
  INSNS(f,i) { if (gen.failed) break; instruction(i); }
  if (gen.labels) { byte(0); byte(0x0b); }
  byte(0); byte(0x0b);
  finish_size(start);
  free(gen.slot);
}

EM_JS(void, deliver_wasm, (unsigned char *bytes,unsigned len), {
  Module['programBytes']=HEAPU8.slice(bytes,bytes+len);
  Module.layout={sections:[],imports:[],functions:[]};
});
EM_JS(void, data_range, (uintptr_t base, size_t size), {
  Module.layout.sections.push([base,size]);
});
EM_JS(void, guest_symbol, (uintptr_t index, const char *name), {
  if (name) Module.layout.imports.push([index, UTF8ToString(name)]);
  else Module.layout.functions.push(index);
});
EM_JS(void, guest_stack, (uintptr_t base, size_t size), {
  Module.layout.stack=[base,size];
});

// Describe relocations after linking. No allocator metadata or unused heap
// bytes are part of the image. Snapshot the contents at activation time.
static void layout(MIR_module_t m) {
  guest_stack((uintptr_t)arena,STACK_BYTES);
  ITEMS(m,i) {
    size_t n;
    switch(i->item_type) {
      case MIR_import_item: guest_symbol((uintptr_t)i->addr,i->u.import_id); continue;
      case MIR_func_item: guest_symbol((uintptr_t)i->addr,NULL); continue;
      case MIR_bss_item: n=i->u.bss->len; break;
      case MIR_data_item: n=i->u.data->nel*_MIR_type_size(ctx,i->u.data->el_type); break;
      case MIR_ref_data_item: n=sizeof(void *); break;
      case MIR_expr_data_item:
        n=_MIR_type_size(ctx,i->u.expr_data->expr_item->u.func->res_types[0]); break;
      default: continue;
    }
    if (n) data_range((uintptr_t)i->addr,n);
  }
}
static int generate_wasm(MIR_module_t m) {
  memset(&gen,0,sizeof gen);
  // MIR_load_module leaves label relocations for the execution engine.
  // Wasm block depths are not code addresses. Never read an unpatched slot,
  // or reuse a pointer into interpreter bytecode after promotion.
  ITEMS(m,i) if (i->item_type==MIR_lref_data_item) {
    reject("label address relocation (lref)");
    return 0;
  }
  if (!arena) arena=malloc(STACK_BYTES);
  if (!arena) return 0;
  unsigned funcs=0, protos=0, pos;
  ITEMS(m,i) {
    if (i->item_type==MIR_func_item) annotate(&i->data,funcs++);
    // C2MIR keeps the original variadic declaration beside the lowered
    // fixed signature with its additional wasm32 argument-buffer pointer.
    if (i->item_type==MIR_proto_item && !i->u.proto->vararg_p) protos++;
  }
  raw("\0asm\1\0\0\0",8);
  byte(1); pos=reserve_size(); uleb(funcs+protos);
  ITEMS(m,i) if (i->item_type==MIR_func_item) {
    MIR_func_t f=i->u.func;
    gen.fn=f;
    signature(f->nargs,VARR_ADDR(MIR_var_t,f->vars),f->nres,f->res_types,f->vararg_p);
  }
  gen.fn=NULL;
  unsigned index=funcs;
  ITEMS(m,i) if (i->item_type==MIR_proto_item && !i->u.proto->vararg_p) {
    MIR_proto_t p=i->u.proto;
    annotate(&i->data,index++);
    signature(VARR_LENGTH(MIR_var_t,p->args),VARR_ADDR(MIR_var_t,p->args),
              p->nres,p->res_types,p->vararg_p);
  }
  finish_size(pos);
  byte(2); pos=reserve_size(); uleb(2);
  name("env"); name("memory"); byte(2); byte(0); byte(0);
  name("env"); name("table"); byte(1); byte(0x70); byte(0); byte(0);
  finish_size(pos);
  byte(3); pos=reserve_size(); uleb(funcs);
  for (unsigned k=0;k<funcs;k++) uleb(k);
  finish_size(pos);
  byte(6); pos=reserve_size(); uleb(1);
  byte(I32); byte(1); i32((uintptr_t)arena+STACK_BYTES); byte(0x0b);
  finish_size(pos);
  byte(7); pos=reserve_size(); uleb(funcs);
  ITEMS(m,i) if (i->item_type==MIR_func_item) {
    name(i->u.func->name); byte(0); uleb((uintptr_t)i->data);
  }
  finish_size(pos);
  // Active element segments populate MIR's reserved table slots at instantiation.
  byte(9); pos=reserve_size(); uleb(funcs);
  ITEMS(m,i) if (i->item_type==MIR_func_item) {
    byte(0); i32((uintptr_t)i->addr); byte(0x0b); uleb(1); uleb((uintptr_t)i->data);
  }
  finish_size(pos);
  byte(10); pos=reserve_size(); uleb(funcs);
  ITEMS(m,i) if (i->item_type==MIR_func_item && !gen.failed) body(i->u.func);
  finish_size(pos);
  while (gen.count) {
    struct annotation a=gen.annotations[--gen.count];
    *a.field=a.previous;
  }
  free(gen.annotations);
  if (!gen.failed) { deliver_wasm(gen.bytes,gen.len); layout(m); }
  free(gen.bytes);
  return !gen.failed;
}
