import assert from 'node:assert/strict';
import {createRequire} from 'node:module';
import {createServer} from 'node:http';
import {readFileSync,writeFileSync,mkdirSync,appendFileSync} from 'node:fs';
import {join} from 'node:path';
import {corpus,root,dist,headers,regression} from './cases.mjs';
import {batches,sourceFor} from './bounded.mjs';
import {seeds,generate,abiCases} from './smith.mjs';
const {chromium}=createRequire(join(root,'package.json'))('playwright-core');
const filter=new RegExp(process.env.FILTER??'.');
const parallel=Number(process.env.JOBS??4);
const timeout=Number(process.env.TIMEOUT_MS??3000);
const mode=process.argv[2]??'upstream';
const baseline=process.argv[3]==='--baseline';
if (process.argv.length>3 && (!baseline || mode!=='upstream' || process.env.FILTER || process.argv.length>4))
  throw Error('--baseline requires the complete upstream suite');
const generated=mode==='csmith' || mode==='csmith-no-jumps';
const dir=join(dist,mode);
if (!generated && !['upstream','legacy','regression','abi','bounded'].includes(mode)) throw Error('Unknown test mode');
if (!Number.isInteger(parallel) || parallel<1 || !(timeout>0)) throw Error('Invalid JOBS or TIMEOUT_MS');
mkdirSync(dir,{recursive:true});

function classify(job,results) {
  const [i,w,c]=results;
  if (job.skip) return 'skip:'+job.skip;
  if (job.failure) return 'generation-or-clang-failure';
  if (results.some(r=>r.error==='timeout')) return 'timeout';
  if (job.expectAbort)
    return results.length===3 && results.every(r=>r.error==='execute' && r.detail.trim()==='Error: guest abort')
      ? 'expected-rejection' : 'abi-assertion-disagreement';
  if (job.rejectLabel) {
    if (i.rc===job.expected && w.error==='unsupported' && w.detail.includes('label address relocation'))
      return 'expected-rejection';
    return 'label-relocation-regression';
  }
  if (job.negative) {
    if ([i,w].every(r=>r.error==='frontend' && r.detail && !/RuntimeError|TypeError|Aborted|opening file/.test(r.detail)))
      return 'expected-rejection';
    if (i.error==='no-main' && w.error==='no-main') return 'no-main';
    return 'unexpected-acceptance';
  }
  if (i.error==='start' || w.error==='start') throw Error('Harness failed: '+(i.detail||w.detail));
  if (w.error==='unsupported') return 'unsupported';
  if (w.error==='validation') return 'validation';
  if (w.error || i.error) {
    if (i.error!==w.error) return 'engine-disagreement';
    if (w.error==='frontend' && /include file|opening file|cannot open|can.t open|not found|No such file/i.test(w.detail))
      return 'missing-header';
    return w.error==='execute'?'both-trapped':w.error;
  }
  if (i.rc!==w.rc || i.out!==w.out) return 'engine-disagreement';
  if (c) {
    if (c.error) return 'reference-failure';
    if (c.rc!==w.rc || c.out!==w.out) return 'clang-disagreement';
  }
  if (job.first && results.some(r=>r.rc!==0 || r.out.length!==8*job.length)) return 'partial-output';
  if (job.expected!==undefined && (w.rc&255)!==job.expected) return 'status-mismatch';
  if (job.stdout!==undefined && w.out!==job.stdout) return 'stdout-mismatch';
  if (job.stderr!==undefined && results.some(r=>r.diagnostics!==job.stderr.trim())) return 'stderr-mismatch';
  return job.expected===undefined && !c ? 'pair-only' : 'pass';
}

const assets=new Map([
  ['/',['text/html','<!doctype html>']],
  ['/test.wasm',['application/wasm',readFileSync(join(dist,'test.wasm'))]],
  ['/guest.mjs',['text/javascript',readFileSync(join(dist,'guest.mjs'))]],
  ['/guest.wasm',['application/wasm',readFileSync(join(dist,'guest.wasm'))]],
  ['/isolated.mjs',['text/javascript',readFileSync(join(dist,'isolated.mjs'))]],
  ['/test.mjs',['text/javascript',readFileSync(join(dist,'test.mjs'))]],
  ['/worker.mjs',['text/javascript',readFileSync(new URL('worker.mjs',import.meta.url))]]
]);
const server=createServer((req,res)=>{
  const asset=assets.get(req.url);
  if (!asset) return res.writeHead(404).end();
  res.setHeader('Content-Type',asset[0]);res.end(asset[1]);
});
const browser=await chromium.launch({executablePath:process.env.CHROME,headless:true});
try {
  await new Promise(ok=>server.listen(0,'127.0.0.1',ok));
  const page=await browser.newPage();
  await page.goto('http://127.0.0.1:'+server.address().port);
  const suite=mode==='bounded' ? batches() : generated ? seeds(mode) : mode==='regression' ? regression() :
    mode==='abi' ? abiCases([...corpus()]) : [...corpus()];
  const jobs=suite.filter(j=>filter.test(j.id) && (mode!=='legacy' || j.id.startsWith('gcc/')));
  if (!jobs.length) throw Error('No tests selected');
  await page.evaluate(async ({headers,timeout})=>{
    const compiler=await WebAssembly.compileStreaming(fetch('/test.wasm'));
    const pool=[];
    window.runOne=async ({job,slot})=>{
      const results=[];
      for (const engine of job.wasm?['interp','wasm','clang']:['interp','wasm']) {
        const init=!pool[slot];
        const worker=pool[slot]??=new Worker('/worker.mjs',{type:'module'});
        results.push(await new Promise((resolve,reject)=>{
          const timer=setTimeout(()=>{
            worker.terminate();pool[slot]=null;
            resolve({error:'timeout',detail:engine});
          },timeout);
          worker.onerror=e=>{clearTimeout(timer); reject(Error(e.message));};
          worker.onmessage=e=>{clearTimeout(timer);resolve(e.data);};
          worker.postMessage({job,engine,...(init?{compiler,headers}:{})});
        }));
      }
      return results;
    };
  },{headers,timeout});

  let next=0;
  const records=[], counts={}, coverage={};
  const path=join(dir,process.env.FILTER?'filtered.json':'report.json');
  const checkpoint=path+'l';
  writeFileSync(checkpoint,'');
  console.log(browser.version(),mode,jobs.length,'tests');
  await Promise.all(Array.from({length:parallel},async (_,slot)=>{
    while (next<jobs.length) {
      const job=jobs[next++];
      if (job.first) job.source=sourceFor(job);
      if (job.seed || job.first || mode==='abi') await generate(job,slot);
      const results=job.skip || job.failure ? [] : await page.evaluate(args=>window.runOne(args),{job,slot});
      const status=classify(job,results);
      counts[status]=(counts[status]??0)+1;
      const {id,expected,stdout,stderr}=job;
      const good=['pass','pair-only','expected-rejection'].includes(status);
      if (good && results[1]?.size) for (const op of results[1].ops)
        coverage[op]=(coverage[op]??0)+1;
      for (const r of results) { delete r.ops; if (!r.diagnostics) delete r.diagnostics; }
      const record={id,status,expected,nativeExpected:job.nativeExpected,stdout,stderr,results,failure:job.failure};
      if (job.first) {
        record.programs=job.length;
        record.divergent=[];
        for (let k=0;k<job.length;k++) {
          const outputs=results.map(r=>r.out?.slice(8*k,8*k+8));
          if (new Set(outputs).size>1) record.divergent.push(job.first+k);
        }
      }
      records.push(record);
      appendFileSync(checkpoint,JSON.stringify(record)+'\n');
      if ((job.first||job.seed) && !good && job.source) writeFileSync(join(dir,(job.first||job.seed)+'.c'),job.source);
      delete job.source; delete job.wasm;
      if (!good && !job.skip && process.env.VERBOSE) console.log(id,status,JSON.stringify(results).slice(0,300));
      if (records.length%200===0) console.log(records.length,'complete');
    }
  }));
  records.sort((a,b)=>a.id.localeCompare(b.id));
  const report={browser:browser.version(),mode,timeout,counts,coverage,records};
  writeFileSync(path,JSON.stringify(report,null,2)+'\n');
  console.log(counts,Object.keys(coverage).length,'linked opcodes in passing programs',path);
  if (baseline) {
    const known=JSON.parse(readFileSync(new URL('./known.json',import.meta.url)));
    const exceptions={};
    for (const {id,status} of records)
      if (status!=='pass') (exceptions[status]??=[]).push(id);
    for (const ids of Object.values(exceptions)) ids.sort();
    assert.equal(new Set(records.map(r=>r.id)).size,records.length,'Duplicate fixture id');
    assert.deepEqual({total:records.length,exceptions},known,'Upstream outcomes changed. Inspect report.json');
    console.log('Matched upstream baseline');
  } else if (records.some(r=>!['pass','pair-only','expected-rejection'].includes(r.status) && !r.status.startsWith('skip:')))
    process.exitCode=1;
} finally {
  await browser.close();server.close();
}
