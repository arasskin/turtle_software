// Optional test of a local VisualizeFS installation, not a Datafriend FSKit module.
// This stages three regular files, then changes their contents outside the mount.
const fs = require("node:fs");
const path = require("node:path");
const assert = require("node:assert/strict");
const run = require("node:util").promisify(require("node:child_process").execFile);
const tool = process.env.VZFS;
assert(tool && path.isAbsolute(tool), "Set VZFS to the absolute path of the Visualize vzfs helper");
const root = fs.mkdtempSync("/private/tmp/df-passthrough-");
const source = root + "/source",
  mount = root + "/target",
  project = mount + "/project";
process.env.FIXTURE_DIR = root + "/db";
for (const dir of [source, source + "/0", source + "/42", mount, process.env.FIXTURE_DIR])
  fs.mkdirSync(dir);
const facts = require(process.argv[2]);
const cmd = async (bin, ...args) => (await run(bin, args, { timeout: 10000 })).stdout;
// Two concurrent mounts, one under test and one representing another session.
// These denials are a negative control, not a complete application sandbox.
async function siblingTest() {
  const other = root + "/other";
  const target = root + "/second";
  const sibling = target + "/project/data";
  fs.mkdirSync(other);
  fs.mkdirSync(target);
  fs.writeFileSync(other + "/data", "session B\n");
  await cmd(tool, "mount", other, target);
  try {
    const own = project + "/42/source";
    assert.equal(await cmd("/bin/cat", sibling), "session B\n");
    const profile =
      '(version 1)(allow default)(deny file-read* file-write* (subpath (param "OTHER")) (subpath (param "BACKING")))';
    const limited = (...args) =>
      cmd(
        "/usr/bin/sandbox-exec",
        "-D",
        "OTHER=" + target,
        "-D",
        "BACKING=" + other,
        "-p",
        profile,
        ...args,
      );
    assert.equal(await limited("/bin/cat", own), "int x = 3;\n");
    const denied = (err) => /Operation not permitted|Permission denied/.test(err.stderr);
    await assert.rejects(limited("/bin/cat", sibling), denied);
    await assert.rejects(limited("/bin/sh", "-c", 'printf "test" > "$1"', "probe", sibling), denied);
    assert.equal(await cmd("/bin/cat", sibling), "session B\n");
    console.log(
      "Same-user process could read the second mount. Scoped process could only access its own mount in the tested operations.",
    );
  } finally {
    await cmd(tool, "unmount", target);
    fs.rmdirSync(target);
    fs.unlinkSync(other + "/data");
    fs.rmdirSync(other);
  }
}
async function probe() {
  for (const [name, value] of Object.entries(facts())) fs.writeFileSync(source + name, value);
  await cmd(tool, "mount", source, mount);
  try {
    console.log((await cmd("/sbin/mount")).split("\n").find((line) => line.includes(mount)));
    const matches = await cmd("rg", "-n", "int x", project);
    assert(matches.includes("42/source"));
    const get = () => fs.promises.readFile(project + "/0/pointer_x", "utf8").then(Number);
    assert.equal(await get(), 100);
    const samples = [];
    let fresh = 0;
    for (let x = 200; x < 300; x++) {
      await fs.promises.writeFile(source + "/0/pointer_x", facts(x)["/0/pointer_x"]);
      const start = performance.now();
      const observed = await get();
      samples.push(performance.now() - start);
      fresh += +(observed === x);
    }
    samples.sort((a, b) => a - b);
    console.log("fresh", fresh, "of 100, readFile ms p50", samples[50], "p95", samples[95]);
    const edit = async (script) => cmd("/bin/sh", "-ec", script, "probe", project + "/42");
    await edit('printf "int x = 2;\\n" > "$1/source"');
    assert.equal(await fs.promises.readFile(project + "/42/source", "utf8"), "int x = 2;\n");
    console.log("direct write succeeded");
    await edit('printf "int x = 3;\\n" > "$1/temp"; /bin/mv "$1/temp" "$1/source"');
    assert.equal(await cmd("/bin/cat", project + "/42/source"), "int x = 3;\n");
    console.log(
      "rename succeeded, backing file:",
      JSON.stringify(fs.readFileSync(source + "/42/source", "utf8")),
    );
    await siblingTest();
  } finally {
    await cmd(tool, "unmount", mount);
    fs.rmdirSync(mount);
    for (const dir of [source, process.env.FIXTURE_DIR]) fs.rmSync(dir, { recursive: true });
    fs.rmdirSync(root);
  }
}
probe().catch((error) => {
  console.error(error);
  process.exitCode = 1;
});
