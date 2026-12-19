// Synthetic macOS probe only. Implements just the RFC 1813 requests made by this test.
// All file handles refer to this fixed fixture. Never expose a user store here.
const net = require("node:net"),
  fs = require("node:fs"),
  { randomUUID } = require("node:crypto");
const run = require("node:util").promisify(require("node:child_process").execFile);
const root = fs.mkdtempSync("/private/tmp/df-nfs-"),
  mount = root + "/volume";
fs.mkdirSync(mount);
process.env.FIXTURE_DIR = root + "/db";
fs.mkdirSync(process.env.FIXTURE_DIR);
const facts = require(process.argv[2]);
// The private fixture is created only for this process.
process.on("exit", () => {
  for (const name of ["datafriend.owner", "lock.mdb", "data.mdb"])
    fs.unlinkSync(process.env.FIXTURE_DIR + "/" + name);
  fs.rmdirSync(process.env.FIXTURE_DIR);
  if (!fs.readdirSync(root).length) fs.rmdirSync(root);
});
// File handles 1, 2 and 3 are directories. 4–6 are facts, 7 is the editor's scratch file.
const names = ["", "", "0", "42", "pointer_x", "title", "source"],
  parents = [0, 1, 1, 1, 2, 3, 3];
const paths = ["", "", "/0", "/42", "/0/pointer_x", "/42/title", "/42/source"];
const assert = require("node:assert/strict");
let sourceId = 6,
  draft = null,
  temp = null;
const times = Array(8).fill(0);
const path = "/" + randomUUID();
const pack = (...parts) =>
  Buffer.concat(
    parts.map((p) => {
      if (Buffer.isBuffer(p)) return p;
      const b = Buffer.alloc(4);
      b.writeUInt32BE(p >>> 0);
      return b;
    }),
  );
const opaque = (b) => pack(b.length, b, Buffer.alloc((4 - (b.length % 4)) % 4));
const handle = (i) => opaque(pack(0, i));
const counts = {};
let timestamp = Math.floor(Date.now() / 1000) - 100,
  tick = 0;
function respond(b) {
  let off = 0;
  const u = () => {
    off += 4;
    return b.readUInt32BE(off - 4);
  };
  const bytes = () => {
    const len = u();
    const v = b.subarray(off, off + len);
    off += Math.ceil(len / 4) * 4;
    return v;
  };
  const xid = u();
  u();
  u();
  const prog = u(),
    ver = u(),
    op = u();
  u();
  bytes();
  u();
  bytes();
  const rpc = (...p) => pack(xid, 1, 0, 0, 0, 0, ...p);
  const bad = () => pack(xid, 1, 0, 0, 0, 3);
  if (process.env.TRACE && op !== 1) console.log("rpc", prog, ver, op);
  if (!op) return rpc();
  if (prog === 100005) {
    if (op === 3) return rpc();
    if (op !== 1 || bytes().toString() !== path) return rpc(13);
    return rpc(0, handle(1), 1, 1);
  }
  if (prog !== 100003 || ver !== 3) return bad();
  counts[op] = (counts[op] || 0) + 1;
  const h = bytes(),
    i = h.readUInt32BE(4);
  if (!i || i >= names.length || names[i] === null) return rpc(70, 0);
  // Resolve only the synthetic, permitted values. Real stores need indexed lookups.
  const view = facts();
  const data = (j) =>
    j === sourceId && draft !== null
      ? draft
      : j === 7 && temp !== null
        ? temp
        : Buffer.from(view[paths[j]] || "");
  const changed = (j) => (times[j] += 1000000);
  const write = (buf) => {
    if (i === sourceId) draft = buf;
    else temp = buf;
    changed(i);
  };
  const writable = i === sourceId || i === 7;
  const attr = (j) => {
    const dir = j <= 3,
      size = dir ? 512 : data(j).length;
    const time = pack(timestamp, j === 4 ? tick : times[j]);
    return pack(
      dir ? 2 : 1,
      j === 3 ? 0o700 : dir ? 0o500 : j >= 6 ? 0o600 : 0o400,
      dir ? 2 : 1,
      process.getuid(),
      process.getgid(),
      0,
      size,
      0,
      size,
      0,
      0,
      0,
      1,
      0,
      j,
      time,
      time,
      time,
    );
  };
  const post = (j) => pack(1, attr(j));
  const ok = (...p) => rpc(0, post(i), ...p);
  // NFSv3 procedure numbers. Return post-op attributes to the kernel.
  switch (op) {
    case 1:
      /* GETATTR */ return rpc(0, attr(i));
    case 3: /* LOOKUP */ {
      const name = bytes().toString();
      const j =
        name === "."
          ? i
          : name === ".."
            ? parents[i]
            : names.findIndex((n, k) => n === name && parents[k] === i);
      if (j < 1) return rpc(2, post(i));
      return rpc(0, handle(j), post(j), post(i));
    }
    case 4:
      /* ACCESS */ return ok(u() & (i === 3 ? 31 : i <= 3 ? 3 : writable ? 13 : 1));
    case 2: /* SETATTR */ {
      if (!writable) return rpc(13, 0, post(i));
      for (let k = 0; k < 3; k++) if (u()) u();
      if (u()) {
        const hi = u(),
          size = u();
        if (hi || size > 60000) return rpc(27, 0, post(i));
        const buf = Buffer.alloc(size);
        data(i).copy(buf);
        write(buf);
      }
      return rpc(0, 0, post(i));
    }
    case 7: /* WRITE */ {
      const hi = u(),
        pos = u(),
        len = u();
      u();
      const inbuf = bytes();
      if (!writable) return rpc(13, 0, post(i));
      if (hi || pos + len > 60000 || len !== inbuf.length) return rpc(27, 0, post(i));
      const old = data(i),
        buf = Buffer.alloc(Math.max(old.length, pos + len));
      old.copy(buf);
      inbuf.copy(buf, pos);
      write(buf);
      return rpc(0, 0, post(i), len, 2, 0, 1);
    }
    case 8: /* CREATE */ {
      const name = bytes().toString();
      if (i !== 3 || name !== "new" || temp !== null || sourceId !== 6) return rpc(13, 0, post(i));
      temp = Buffer.alloc(0);
      names[7] = "new";
      parents[7] = 3;
      changed(3);
      return rpc(0, 1, handle(7), post(7), 0, post(3));
    }
    case 14: /* RENAME */ {
      const from = bytes().toString(),
        to = bytes().readUInt32BE(4),
        dest = bytes().toString();
      if (i !== 3 || to !== 3 || from !== "new" || dest !== "source" || temp === null)
        return rpc(13, 0, post(i), 0, post(i));
      names[6] = null;
      parents[6] = 0;
      names[7] = "source";
      paths[7] = "/42/source";
      sourceId = 7;
      draft = temp;
      temp = null;
      changed(3);
      return rpc(0, 0, post(i), 0, post(i));
    }
    case 21:
      /* COMMIT */ return rpc(0, 0, post(i), 0, 1);
    case 6: /* READ */ {
      u();
      const offset = u(),
        count = u(),
        buf = data(i);
      const s = buf.subarray(offset, offset + count);
      return ok(s.length, Number(offset + s.length >= buf.length), opaque(s));
    }
    case 16:
    /* READDIR */ case 17: /* READDIRPLUS */ {
      u();
      const cookie = u();
      const entries = [
        [".", i],
        ["..", parents[i]],
      ];
      names.forEach((n, k) => {
        if (k > 1 && parents[k] === i) entries.push([n, k]);
      });
      const result = entries.map(([n, j], k) =>
        pack(1, 0, j, opaque(Buffer.from(n)), 0, k + 1, ...(op === 17 ? [post(j), 1, handle(j)] : [])),
      );
      return ok(0, 0, ...result.slice(cookie), 0, 1);
    }
    case 18:
      /* FSSTAT */ return ok(0, 1 << 22, 0, 1 << 21, 0, 1 << 21, 0, 64, 0, 58, 0, 58, 0);
    case 19:
      /* FSINFO */ return ok(65536, 32768, 512, 65536, 32768, 512, 8192, 0, 1 << 24, 0, 1, 0x18);
    case 20:
      /* PATHCONF */ return ok(1, 255, 1, 1, 0, 1);
    default:
      return bad();
  }
}
const peers = new Set();
const server = net.createServer((c) => {
  peers.add(c);
  c.on("close", () => peers.delete(c));
  c.on("error", () => c.destroy());
  let buf = Buffer.alloc(0);
  c.on("data", (chunk) => {
    buf = Buffer.concat([buf, chunk]);
    try {
      while (buf.length >= 4) {
        const n = buf.readUInt32BE(0) & 0x7fffffff;
        if (n > 131072) return c.destroy();
        if (buf.length < n + 4) break;
        const res = respond(buf.subarray(4, n + 4));
        buf = buf.subarray(n + 4);
        c.write(pack(res.length | 0x80000000, res));
      }
    } catch (e) {
      console.log(e.message);
      c.destroy();
    }
  });
});
async function probe() {
  const port = server.address().port;
  const options =
    "rw,noac,nonegnamecache,nobrowse,noexec,nodev,nosuid,nfsvers=3,tcp,nolocks,soft,retrycnt=1,retrans=2,timeo=5,port=" +
    port +
    ",mountport=" +
    port;
  const cmd = async (bin, ...args) => (await run(bin, args, { timeout: 5000 })).stdout;
  let mounted = false;
  // Always use absolute paths. A synchronous chdir to our own mount can stall the server.
  try {
    await run("/sbin/mount", ["-t", "nfs", "-o", options, "127.0.0.1:" + path, mount], {
      timeout: 10000,
    });
    mounted = true;
    console.log("listing", await cmd("/bin/ls", "-R", mount));
    console.log("search", await cmd("rg", "-n", "int x", mount));
    await assert.rejects(fs.promises.readFile(mount + "/42/private"), { code: "ENOENT" });
    await assert.rejects(fs.promises.writeFile(mount + "/0/pointer_x", "999"), { code: "EACCES" });
    const cat = async () => Number(await cmd("/bin/cat", mount + "/0/pointer_x"));
    console.log("start", await cat());
    facts(150);
    console.log("unchanged mtime after update to 150: read", await cat());
    tick++;
    facts(151);
    console.log("1 ns mtime increment after update to 151: read", await cat());
    const samples = [],
      initial = { ...counts };
    for (let x = 200; x < 300; x++) {
      tick += 1000000;
      facts(x);
      const now = performance.now();
      const read = Number(await fs.promises.readFile(mount + "/0/pointer_x", "utf8"));
      samples.push(performance.now() - now);
      assert.equal(read, x);
    }
    samples.sort((a, b) => a - b);
    console.log(
      "readFile 100/100 fresh. ms p50",
      samples[50],
      "p95",
      samples[95],
      "GETATTR",
      counts[1] - initial[1],
      "READ",
      counts[6] - initial[6],
    );
    const edit = async (script) => cmd("/bin/sh", "-ec", script, "probe", mount + "/42");
    const apply = () => {
      assert(draft);
      console.log("draft", draft.toString());
      facts(draft.toString());
      draft = null;
    };
    await edit('printf "int x = 2;\\n" > "$1/source"');
    assert.equal(facts()["/42/source"], "int x = 1;\n");
    assert.equal(await cmd("/bin/cat", mount + "/42/source"), "int x = 2;\n");
    apply();
    assert.equal(facts()["/42/source"], "int x = 2;\n");
    await edit('printf "int x = 3;\\n" > "$1/new"; /bin/mv "$1/new" "$1/source"');
    assert.equal(facts()["/42/source"], "int x = 2;\n");
    apply();
    assert.equal(facts()["/42/source"], "int x = 3;\n");
    assert.equal(await cmd("/bin/cat", mount + "/42/source"), "int x = 3;\n");
    console.log("direct write and rename passed");
  } finally {
    if (mounted) await run("/sbin/umount", [mount], { timeout: 8000 });
    console.log(counts);
    fs.rmdirSync(mount);
  }
}
server.listen(0, "127.0.0.1", () =>
  probe()
    .catch((e) => {
      console.error(e);
      process.exitCode = 1;
    })
    .finally(() => {
      for (const c of peers) c.destroy();
      server.close();
    }),
);
