import { WASI } from "node:wasi";
import { readFile } from "node:fs/promises";
const wasi = new WASI({version:"preview1",args:["test","200"]});
const {instance}=await WebAssembly.instantiate(await readFile(process.argv[2]),wasi.getImportObject());
process.exitCode=wasi.start(instance);
