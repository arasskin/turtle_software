import {prepare,activate} from './isolated.mjs';
import load from './test.mjs';

// Compile once per worker. Each case and engine gets fresh memory and tables.
let compiler, headers;
const decode = a=>new TextDecoder().decode(Uint8Array.from(a)).replaceAll('\r\n','\n');
function output(bytes) {
  return b=>{
    if (b===null) return;
    if (bytes.length>=65536) throw Error('output limit');
    bytes.push(b);
  };
}
async function isolation(m,install) {
  const {programBytes,layout,compilerMemory,compilerTable}=m;
  const second=await prepare(programBytes,layout);
  const slot=layout.functions[0], prior=compilerTable.get(slot);
  m._snapshot();
  const a=install(m.image), b=second(m.image);
  const address=a.api.address();
  const original=()=>new DataView(compilerMemory.buffer).getInt32(address,true);
  if (new Set([a.memory,b.memory,compilerMemory]).size!==3 ||
      new Set([a.table,b.table,compilerTable,a.runtime.guestTable,b.runtime.guestTable]).size!==5 ||
      original()!==41 || b.api.address()!==address || a.api.main()!==42 ||
      b.api.current()!==41 || original()!==41)
    throw Error('Workspace write escaped its instance');
  a.table.set(slot,null);
  if (!b.table.get(slot) || compilerTable.get(slot)!==prior)
    throw Error('Workspace table mutation escaped its instance');
  m._close_program();
  if (b.api.main()!==42 || b.api.main()!==43) throw Error('Compiler lifetime dependency');
  return 42;
}

// The two ABI fixtures with stdout use only these three wasm32 conversions.
// Read the reference module's va_list independently of the MIR printf adapter.
function printABI(memory,fmt,args,write) {
  const bytes=new Uint8Array(memory.buffer);
  const word=new DataView(memory.buffer);
  function string(p) {
    const end=bytes.indexOf(0,p);
    if (end<0) throw Error('Missing string terminator');
    return decode(bytes.subarray(p,end));
  }
  const text=string(fmt).replace(/%lu|%./g,token=>{
    const v=word.getUint32(args,true);
    args+=4;
    if (token==='%s') return string(v);
    if (token==='%d') return String(v|0);
    if (token==='%lu') return String(v);
    throw Error('Unexpected reference conversion '+token);
  });
  const encoded=new TextEncoder().encode(text);
  encoded.forEach(write);
  return encoded.length;
}

async function run(job,engine) {
  let phase='start';
  const out=[], err=[], log=[], ops=[], unbound=[], wide=[];
  const detail = () => [...log,decode(err)].join('\n').trim().slice(-650);
  try {
    if (engine==='clang') {
      phase='reference';
      const write=output(out);
      const {instance}=await WebAssembly.instantiate(Uint8Array.from(job.wasm),{env:{
        putchar(b) { write(b);return b; },
        printf(fmt,args) { return printABI(instance.exports.memory,fmt,args,write); },
        abort() { throw Error('guest abort'); }
      }});
      phase='execute';
      return {rc:instance.exports.main()|0,out:decode(out)};
    }
    const m=await load({
      instantiateWasm(imports,ready) { ready(new WebAssembly.Instance(compiler,imports),compiler); },
      ops,unbound,wide,declarations:[],stdout:output(out),stderr:output(err),
      printErr:s=>log.push(s),print:s=>log.push(s)
    });
    m.FS.mkdir('/sdk');
    for (const [name,src] of Object.entries(headers))
      if (job.wasm || !name.startsWith('smith/')) m.FS.writeFile('/sdk/'+name.replace(/^smith\//,''),src);
    const compiled=engine==='wasm';
    phase='frontend';
    const build=m.cwrap('prepare_test','number',['array','number','string','number','number']);
    const bytes=job.bytes?Uint8Array.from(job.bytes):new TextEncoder().encode(job.source);
    const input=new Uint8Array(bytes.length+1);
    input.set(bytes);
    const rc=build(input,bytes.length,job.id.split('/').pop(),Number(job.raw),Number(compiled));
    if (rc<0) {
      const reason=['','frontend','multi-module','no-main','signature'][-rc];
      return {error:reason,detail:detail()};
    }
    phase='emit';
    let invoke=m._run_test, size, runtime=m;
    if (compiled) {
      if (!m._emit_program()) return {error:'unsupported',detail:detail(),ops};
      phase='validation';
      size=m.programBytes.byteLength;
      const install=await prepare(m.programBytes,m.layout,{
        unbound,stdout:output(out),stderr:output(err),printErr:s=>log.push(s)
      });
      if (job.isolation) return {rc:await isolation(m,install),out:'',size,ops};
      const guest=activate(m,install);
      runtime=guest.runtime;
      m._close_program();
      const a=runtime._test_args();
      const args=wide.map((w,i)=>w?BigInt([1,a,a+4][i]):[1,a,a+4][i]);
      invoke=()=>Number(BigInt.asIntN(32,BigInt(guest.api.main(...args)??0)));
    }
    // The demo uses trapping placeholders for unresolved imports. Don't run
    // those in the tests or attribute the resulting trap to code generation.
    if (unbound.length) return {error:'unbound',detail:unbound.join(', '),ops};
    phase='execute';
    let result;
    try { result=invoke(); runtime._flush_test(); }
    catch(e) {
      if (e.testExit===undefined) throw e;
      result=e.testExit;
    }
    return {rc:result,out:decode(out),diagnostics:decode(err).trim().slice(-650),size,ops};
  } catch(e) {
    return {error:phase,detail:(String(e)+' '+detail()).slice(0,800),ops};
  }
}
self.onmessage=async ({data})=>{
  if (data.compiler) { compiler=data.compiler; headers=data.headers; }
  self.postMessage(await run(data.job,data.engine));
};
