import {promisify} from 'node:util';
import {execFile} from 'node:child_process';
import {readFileSync,mkdirSync,writeFileSync,existsSync} from 'node:fs';
import {join} from 'node:path';
import {dist,root,headers} from './cases.mjs';

const exec=promisify(execFile);
const options=['--no-argc','--no-packed-struct','--max-funcs','4','--max-block-depth','3',
  '--max-block-size','3','--max-array-len-per-dim','5'];
const bin=join(dist,'install/bin/csmith');
const inc=join(dist,'install/include/csmith-2.3.0');
const clang=process.env.WASM_CLANG??'/usr/bin/clang';
const tmp=join(dist,'reference',String(process.pid));
const args=['--target=wasm32-unknown-unknown','-O1','-ffreestanding','-mbulk-memory',
  '-nostdlib','-Wl,--no-entry','-Wl,--export=main','-Wl,-z,stack-size=1048576','-I',tmp];
// The generated main normally prints its checksum through libc. Return all
// 32 bits instead, avoiding variadic I/O and process exit-code truncation.
const prefix='#include "csmith.h"\n#define platform_main_end(crc, flag) return (int)(crc)\n';
function referenceSetup() {
  if (!existsSync(clang)) throw Error('Set WASM_CLANG to the wasm-enabled clang executable');
  mkdirSync(tmp,{recursive:true});
}

export function seeds(mode) {
  referenceSetup();
  if (!existsSync(bin)) throw Error('Run browser/tests/csmith.sh first');
  // Csmith otherwise probes the host and writes platform.info in the source tree.
  writeFileSync(join(tmp,'platform.info'),'integer size = 4\npointer size = 4\n');
  for (const h of ['csmith.h','random_inc.h','platform_generic.h','safe_math.h'])
    headers['smith/'+h]=readFileSync(join(inc,h),'utf8');
  for (const [h,text] of Object.entries(headers))
    writeFileSync(join(tmp,h.replace(/^smith\//,'')),text);
  const start=Number(process.env.SEED??1), count=Number(process.env.COUNT??100);
  if (![start,count].every(n=>Number.isSafeInteger(n)&&n>0) || start+count>2**32)
    throw Error('Invalid seed range');
  return Array.from({length:count},(_,i)=>({id:mode+'/'+(start+i),seed:start+i,noJumps:mode==='csmith-no-jumps'}));
}

// These upstream expectations assume 64-bit pointers or long. Compare the
// original sources independently under the same wasm32 data model instead.
export function abiCases(corpus) {
  referenceSetup();
  for (const h of ['stdio.h','assert.h']) writeFileSync(join(tmp,h),headers[h]);
  const names=['lacc/initialize.c','lacc/struct-alignment.c','lacc/union.c',
    'lacc/struct-padding.c','new/bf2.c','new/block-move-small.c'];
  const jobs=corpus.filter(job=>names.includes(job.id));
  if (jobs.length!==names.length) throw Error('Missing ABI fixture');
  for (const job of jobs) {
    job.abi=true;
    job.expectAbort=job.id==='lacc/struct-padding.c';
    job.nativeExpected=job.expected;
    delete job.stdout;
    delete job.expected;
  }
  return jobs;
}

export async function generate(job,slot) {
  if (job.first) referenceSetup();
  const file=join(tmp,'slot'+slot+'.c');
  const limits={timeout:15000,maxBuffer:4*1024*1024};
  try {
    if (job.seed) {
      const flags=job.noJumps?[...options,'--no-jumps']:options;
      const {stdout}=await exec(bin,['--seed',String(job.seed),...flags],{...limits,cwd:tmp});
      if (!stdout.includes('platform_main_end(crc32_context')) throw Error('Missing checksum');
      job.source=prefix+stdout;
    }
    writeFileSync(file,job.source);
    await exec(clang,[...args,...(job.first||job.abi?['-Wl,--allow-undefined']:[]),file,'-o',file+'.wasm'],limits);
    job.wasm=[...readFileSync(file+'.wasm')];
  } catch (e) { job.failure=(e.stderr||e.message).slice(-1200); }
}
