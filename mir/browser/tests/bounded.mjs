// Bounded, deterministic C programs. Each seed is a complete, independently
// replayable test. Batch their entry points to amortize compiler startup.
// All integer overflow is unsigned, shifts are in range, and divisors nonzero.
function program(seed) {
  let x=seed;
  function random(n) {
    x=(Math.imul(x,1664525)+1013904223)>>>0;
    const mixed=Math.imul(x^(x>>>16),0x45d9f3b)>>>0;
    return n===undefined ? mixed : mixed%n;
  }
  const pick=a=>a[random(a.length)];
  const literal=()=>pick([random()+'u',random()+'u','0u','1u','2147483648u','4294967295u']);
  function expr(depth) {
    if (!depth) return pick(['x','y','a[i&3]','i',literal()]);
    const l=expr(depth-1),r=expr(depth-1);
    switch(random(12)) {
      case 0: return '('+l+' % ('+r+'|1u))';
      case 1: return '('+l+' / ('+r+'|1u))';
      case 2: return '('+l+' << ('+r+'&31u))';
      case 3: return '('+l+' >> ('+r+'&31u))';
      case 4: return '((unsigned short)('+l+') + '+r+')';
      case 5: return '((unsigned)(((unsigned long long)'+l+' * '+r+') >> 32))';
      case 6: return '('+l+' < '+r+' ? y : x)';
      case 7: return '((unsigned)((int)('+l+'&32767u) - 1731) ^ '+r+')';
      default:return '('+l+pick([' + ',' * ',' ^ ',' | ',' - ',' & '])+r+')';
    }
  }
  const body=Array.from({length:3},()=>pick(['x','y','a[i&3]','*p'])+
    pick([' ^= ',' += ',' = ',' *= '])+expr(2)+';');
  const loop=pick([
    body.join('\n'),
    'switch(x&3u) { case 0: '+body[0]+' break; case 1: '+body[1]+' break; default: '+body[2]+' }',
    'if(x<y) { '+body[0]+' } else { '+body[1]+' } '+body[2],
    'if (y&4u) { '+body[1]+' continue; } '+body[2]+body[0]
  ]);
  return `static volatile unsigned start${seed}=${random()}u;
static unsigned run${seed}(void) {
  unsigned x=start${seed}, y=${literal()}, a[4]={x,y,${literal()},${literal()}};
  for(unsigned i=0;i<${random(15)+2}u;i++) {
    unsigned *p=&a[(y>>3)&3u];
    ${loop}
    y+=i+1;
  }
  return x^(y*33u)^a[0]^(a[1]*3u)^(a[2]*5u)^(a[3]*7u);
}
`;
}

export function batches() {
  const start=Number(process.env.SEED??1), count=Number(process.env.COUNT??256);
  if (![start,count].every(n=>Number.isSafeInteger(n)&&n>0) || start+count>2**32)
    throw Error('Invalid seed range');
  const jobs=[];
  for (let i=start;i<start+count;i+=64)
    jobs.push({id:'bounded/'+i,first:i,length:Math.min(64,start+count-i)});
  return jobs;
}

export function sourceFor(job) {
  const seeds=Array.from({length:job.length},(_,i)=>job.first+i);
  return seeds.map(program).join('\n')+`
extern int putchar(int);
static void report(unsigned x) {
  for (int n=0;n<8;n++) { putchar('A'+(x&15)); x>>=4; }
}
int main(void) {
${seeds.map(s=>'  report(run'+s+'());').join('\n')}
  return 0;
}
`;
}
