import createRuntime from './guest.mjs';

let runtimeCode;
function loadRuntime(options) {
  runtimeCode ??= WebAssembly.compileStreaming(fetch(new URL('guest.wasm',import.meta.url)));
  return runtimeCode.then(code=>createRuntime({...options,
    instantiateWasm(imports,ready) { ready(new WebAssembly.Instance(code,imports),code); }
  }));
}

// Resolve by name against a fresh guest runtime. The compiler sends numbers,
// names and bytes only. Never import one of its functions, memories or tables.
export async function prepare(bytes, layout, options={}) {
  const [code,runtime]=await Promise.all([WebAssembly.compile(bytes),loadRuntime(options)]);
  const {stack,sections,imports,functions}=layout;
  const [base,size]=stack;
  let end=base+size;
  for (const [start,n] of sections) end=Math.max(end,start+n);
  // MIR uses absolute wasm32 addresses, including pointers stored in objects.
  // Reserve the complete address span before the guest makes heap allocations.
  if (end>128*1024*1024) throw Error('Guest image exceeds address limit');
  const low=runtime._reserve_image(end);
  if (!low || base<low || sections.some(([start])=>start<low))
    throw Error('Guest image overlaps runtime');
  const memory=runtime.guestMemory, callbacks=runtime.guestTable;
  let slots=1;
  for (const [index] of imports) slots=Math.max(slots,index+1);
  for (const index of functions) {
    if (index<callbacks.length) throw Error('Callback slot overlaps runtime');
    slots=Math.max(slots,index+1);
  }
  const table=new WebAssembly.Table({element:'anyfunc',initial:slots,maximum:slots});
  const resolve=runtime.cwrap('import_index','number',['string']);
  for (const [index,name] of imports) {
    const address=resolve(name);
    if (!address || !index) throw Error('Unresolved import '+name);
    table.set(index,callbacks.get(address));
  }
  callbacks.grow(slots-callbacks.length);
  return image=>{
    const heap=new Uint8Array(memory.buffer);
    for (const [start,bytes] of image) heap.set(bytes,start);
    const api=new WebAssembly.Instance(code,{env:{memory,table}}).exports;
    // Native guest callbacks (for example qsort) use the runtime's table.
    for (const index of functions) callbacks.set(index,table.get(index));
    return {api,runtime,table,memory};
  };
}

export function activate(compiler,install) {
  compiler._snapshot();
  const image=compiler.image;
  compiler.image=compiler.layout=compiler.programBytes=null;
  return install(image);
}
