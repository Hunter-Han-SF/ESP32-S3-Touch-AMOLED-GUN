// Run with Node 24: node firmware/tools/exterior_atlas/serve.mjs
// Open the printed local URL and click Export. A page reload can resume the current host's bake;
// the run directory is stable across server restarts, and ATLAS_REUSE_DIR (paths separated by the
// OS path delimiter, e.g. ";" on Windows) copies matching frames from earlier runs.
// ATLAS_PILOT=1 bakes the trimmed pilot plan without touching the firmware outputs.
import { execFile } from 'node:child_process';
import { createHash, randomBytes } from 'node:crypto';
import { copyFile, mkdir, mkdtemp, open, rename, rm, readFile, writeFile, stat } from 'node:fs/promises';
import { createRequire } from 'node:module';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { promisify } from 'node:util';

const here = dirname(fileURLToPath(import.meta.url));
const repo = resolve(here, '../../..');
const web = join(repo, 'web');
const webRequire = createRequire(join(web, 'package.json'));
const { createServer, normalizePath } = await import(pathToFileURL(webRequire.resolve('vite')));
const run = promisify(execFile);
const packer = join(here, 'pack.py');
const python = process.env.ATLAS_PYTHON || 'python';
const pilot = /^(1|true|yes)$/i.test(process.env.ATLAS_PILOT ?? '');
const plan = JSON.parse((await run(python, ['-I', packer, '--plan', ...(pilot ? ['--pilot'] : [])])).stdout);
const build = join(repo, 'firmware/build/atlas-exterior');
await mkdir(build, { recursive: true });
await writeFile(join(build, '.gitignore'), '*\n', { flag: 'wx' }).catch(error => {
  if (error.code !== 'EEXIST') throw error;
});

// A stable run directory keyed by the plan fingerprint lets a bake resume across processes.
const fingerprint = createHash('sha256').update(JSON.stringify(plan)).digest('hex').slice(0, 16);
const pointerPath = join(build, 'current-run.json');
async function fileExists(path) {
  try {
    await stat(path);
    return true;
  } catch { return false; }
}
let pngDirectory;
const pointer = await readFile(pointerPath, 'utf8').then(JSON.parse).catch(() => null);
if (pointer?.fingerprint === fingerprint && typeof pointer.directory === 'string' && await fileExists(pointer.directory)) {
  pngDirectory = pointer.directory;
  console.log(`Resuming run directory ${pngDirectory}`);
} else {
  pngDirectory = await mkdtemp(join(build, 'run-'));
  await writeFile(pointerPath, JSON.stringify({ fingerprint, pilot, directory: pngDirectory }, null, 2) + '\n');
}
await Promise.all(plan.models.map(name => mkdir(join(pngDirectory, name), { recursive: true })));

const port = Number(process.env.ATLAS_PORT || 4187);
if (!Number.isInteger(port) || port < 1 || port > 65535) throw new Error('Invalid ATLAS_PORT');
const address = `127.0.0.1:${port}`;
const origin = `http://${address}`;
const key = randomBytes(24).toString('hex');
const saved = new Set();
const writing = new Set();
let packing;
let result;

const PNG_SIGNATURE = Buffer.from('89504e470d0a1a0a', 'hex');
const PNG_IEND = Buffer.from('0000000049454e44ae426082', 'hex');

function pngHeaderOk(head) {
  return head.length >= 33 && head.subarray(0, 8).equals(PNG_SIGNATURE) &&
    head.readUInt32BE(8) === 13 && head.toString('ascii', 12, 16) === 'IHDR' &&
    head.readUInt32BE(16) === plan.width && head.readUInt32BE(20) === plan.height &&
    head[24] === 8 && (head[25] === 2 || head[25] === 6);
}

function pngTailOk(tail) {
  return tail.length === 12 && tail.equals(PNG_IEND);
}

async function validPngFile(path) {
  let handle;
  try {
    handle = await open(path, 'r');
    const size = (await handle.stat()).size;
    if (size < 45) return false;
    const head = Buffer.alloc(33);
    if ((await handle.read(head, 0, 33, 0)).bytesRead !== 33) return false;
    const tail = Buffer.alloc(12);
    if ((await handle.read(tail, 0, 12, size - 12)).bytesRead !== 12) return false;
    return pngHeaderOk(head) && pngTailOk(tail);
  } catch { return false; } finally { await handle?.close(); }
}

async function scan(label) {
  let found = 0;
  for (const [index, entry] of plan.entries.entries()) {
    if (saved.has(index)) continue;
    if (await validPngFile(join(pngDirectory, entry.path))) {
      saved.add(index);
      found += 1;
    }
  }
  if (found) console.log(`Found ${found} valid frame(s) already in the run directory (${label})`);
}

// Git Bash (MSYS) can rewrite `C:\a` to `C;\a` when exporting env vars; repair that artifact.
function splitReuseDirectories(value) {
  const merged = [];
  for (const item of value.split(';').map(part => part.trim())) {
    if (!item) continue;
    if (merged.length > 0 && /^[A-Za-z]$/.test(merged[merged.length - 1]) && /^[\\/]/.test(item)) {
      merged[merged.length - 1] = `${merged[merged.length - 1]}:${item}`;
    } else {
      merged.push(item);
    }
  }
  return merged;
}

const reuseDirectories = splitReuseDirectories(process.env.ATLAS_REUSE_DIR ?? '');
for (const directory of reuseDirectories) {
  if (!await fileExists(directory)) console.log(`Reuse directory is missing: ${directory}`);
}

async function reuse() {
  let copied = 0;
  for (const [index, entry] of plan.entries.entries()) {
    if (saved.has(index)) continue;
    for (const directory of reuseDirectories) {
      const source = join(directory, entry.path);
      if (await validPngFile(source)) {
        await mkdir(dirname(join(pngDirectory, entry.path)), { recursive: true });
        await copyFile(source, join(pngDirectory, entry.path));
        saved.add(index);
        copied += 1;
        break;
      }
    }
  }
  if (copied) console.log(`Reused ${copied} frame(s) from ${reuseDirectories.join(';')}`);
}

async function loadPackedResult() {
  const complete = plan.entries.every((entry, index) => entry.probe || saved.has(index));
  if (!complete) return;
  try {
    const info = JSON.parse(await readFile(join(pngDirectory, 'pack-info.json'), 'utf8'));
    if (info?.output && await fileExists(info.output)) result = info;
  } catch { /* a fresh bake has no result yet */ }
}

function respond(res, status, value) {
  res.writeHead(status, { 'Content-Type': 'application/json', 'Cache-Control': 'no-store' });
  res.end(JSON.stringify(value));
}

async function readFrame(req) {
  // Even an uncompressed 480x320 RGBA PNG fits in this bound.
  const limit = 700 * 1024;
  if (Number(req.headers['content-length']) > limit) throw new Error('PNG exceeds the upload limit');
  const chunks = [];
  let length = 0;
  for await (const chunk of req) {
    length += chunk.length;
    if (length > limit) throw new Error('PNG exceeds the upload limit');
    chunks.push(chunk);
  }
  const png = Buffer.concat(chunks, length);
  if (png.length < 45 || !pngHeaderOk(png.subarray(0, 33)) ||
      ![2, 6].includes(png[25]) || !pngTailOk(png.subarray(-12))) {
    throw new Error(`Expected a complete ${plan.width}x${plan.height} RGB PNG`);
  }
  return png;
}

async function pack() {
  const { stdout, stderr } = await run(python, ['-I', packer, pngDirectory, ...(pilot ? ['--pilot'] : [])],
    { windowsHide: true, maxBuffer: 64 * 1024 * 1024 });
  if (stderr.trim()) console.log(stderr.trim());
  result = JSON.parse(stdout);
  await writeFile(join(pngDirectory, 'pack-info.json'), JSON.stringify(result, null, 2) + '\n');
  await scan('after packing');
  console.log(`Wrote ${result.output} (${result.bytes} bytes, quality ${result.quality})`);
  return result;
}

function remaining() {
  return plan.entries.filter((entry, index) => !saved.has(index));
}

async function api(req, res, route) {
  if (req.method === 'GET' && route === '/api/plan') {
    return respond(res, 200, { ...plan, key, saved: [...saved], pngDirectory, result });
  }
  if (req.method === 'GET' && route === '/api/status') {
    const pending = remaining();
    const byKind = {};
    for (const entry of pending) byKind[entry.kind] = (byKind[entry.kind] ?? 0) + 1;
    return respond(res, 200, {
      saved: saved.size, total: plan.entries.length, pendingByKind: byKind,
      pendingPacked: pending.filter(entry => !entry.probe).length,
      packing: !!packing && !result, pilot, pngDirectory, result,
    });
  }
  if (req.method !== 'POST') return respond(res, 405, { error: 'Expected POST' });
  if (req.headers.origin !== origin || req.headers['x-atlas-key'] !== key) {
    return respond(res, 403, { error: 'Expected a same-origin exporter request' });
  }
  if (route === '/api/pack') {
    if (result) return respond(res, 200, result);
    if (remaining().some(entry => !entry.probe)) return respond(res, 409, { error: 'The capture set is incomplete' });
    packing ??= pack().catch(error => { packing = undefined; throw error; });
    return respond(res, 200, await packing);
  }
  const match = /^\/api\/frames\/(0|[1-9]\d{0,4})$/.exec(route);
  const index = match && Number(match[1]);
  if (!match || !plan.entries[index]) return respond(res, 404, { error: 'Unknown frame index' });
  if (req.headers['content-type'] !== 'image/png') return respond(res, 415, { error: 'Expected image/png' });
  if (saved.has(index)) { req.resume(); return respond(res, 200, { saved: index }); }
  if (writing.has(index)) return respond(res, 409, { error: 'Frame upload already in progress' });
  writing.add(index);
  const target = join(pngDirectory, plan.entries[index].path);
  const temporary = target + '.upload';
  try {
    const png = await readFrame(req);
    await writeFile(temporary, png, { flag: 'wx' });
    await rename(temporary, target);
    saved.add(index);
    if (saved.size === 1 || saved.size % 32 === 0 || saved.size === plan.entries.length) {
      console.log(`Captured ${saved.size}/${plan.entries.length}`);
    }
    respond(res, 200, { saved: index });
  } finally {
    writing.delete(index);
    await rm(temporary, { force: true });
  }
}

await scan('startup');
await reuse();
await loadPackedResult();
if (result) console.log(`This plan is already packed: ${result.output}`);

const threeDirectory = dirname(webRequire.resolve('three'));
const server = await createServer({
  root: here, configFile: false, publicDir: false, envDir: false,
  cacheDir: join(build, 'vite-cache'), assetsInclude: ['**/*.glb'],
  resolve: { alias: [
    { find: /^three$/, replacement: normalizePath(join(threeDirectory, 'three.module.js')) },
    { find: 'three/addons', replacement: normalizePath(resolve(threeDirectory, '../examples/jsm')) },
  ] },
  optimizeDeps: { noDiscovery: true, include: ['three', 'three/addons/loaders/GLTFLoader.js', 'three/addons/lights/RectAreaLightUniformsLib.js'] },
  server: {
    host: '127.0.0.1', port, strictPort: true, open: false, cors: false, hmr: false, watch: null,
    fs: { strict: true, allow: [here, join(web, 'src'), join(web, 'node_modules'),
      join(repo, 'shared/catalog.json'), join(repo, 'assets/models'), join(build, 'vite-cache')] },
  },
  plugins: [{
    name: 'exterior-atlas-writer',
    configureServer(vite) {
      vite.middlewares.use((req, res, next) => {
        if (req.headers.host !== address) return respond(res, 403, { error: 'Use the printed loopback address' });
        const route = (req.url ?? '').split('?')[0];
        if (!route.startsWith('/api/')) return next();
        api(req, res, route).catch(error => {
          console.error(error.message);
          if (!res.headersSent) respond(res, 400, { error: error.message });
        });
      });
    },
  }],
});
await server.listen();
console.log(`Exterior atlas exporter (${pilot ? 'pilot' : 'full'} plan): ${origin}/`);
console.log(`Source PNGs: ${pngDirectory}`);
