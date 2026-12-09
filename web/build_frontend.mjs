import { build } from "esbuild";
import { copyFile, cp, mkdir, readdir, readFile, rm, writeFile } from "node:fs/promises";
import { createHash } from "node:crypto";
import { fileURLToPath } from "node:url";

process.chdir(fileURLToPath(new URL('.', import.meta.url)));
await mkdir('dist', { recursive: true });
// Remove earlier esbuild outputs so dist/ holds only the chunks this build
// references. Engine artifacts (compiler.wasm, simulator_*.{js,wasm}) stay.
for (const name of await readdir('dist')) {
  if (/^(app\.(js|css)|chunk-[\w-]+\.js|editor\.worker\.js|language\.worker\.js|runtime\.js)(\.map)?$/.test(name) || name === 'assets') {
    await rm(`dist/${name}`, { recursive: true, force: true });
  }
}
// A build id derived from the frontend sources, bundled examples, and engine
// binaries. Every script, stylesheet, worker, example manifest, and Wasm URL
// carries it as a query string so browsers never serve stale cached assets.
async function buildId() {
  const hash = createHash('sha256');
  const walk = async directory => {
    for (const entry of (await readdir(directory, { withFileTypes: true })).sort((a, b) => a.name.localeCompare(b.name))) {
      const path = `${directory}/${entry.name}`;
      if (entry.isDirectory()) await walk(path);
      else hash.update(path).update(await readFile(path));
    }
  };
  await walk('site');
  await walk('../compiler/examples');
  for (const name of (await readdir('dist')).filter(name => /\.wasm$|^simulator_\d+\.js$|^variants\.json$/.test(name)).sort()) {
    hash.update(name).update(await readFile(`dist/${name}`));
  }
  return hash.digest('hex').slice(0, 12);
}
const id = await buildId();
await build({
  absWorkingDir: fileURLToPath(new URL('.', import.meta.url)),
  define: { 'globalThis.__JM_BUILD_ID__': JSON.stringify(id) },
  entryPoints: {
    app: 'site/app.js',
    'editor.worker': 'node_modules/monaco-editor/esm/vs/editor/editor.worker.js',
    'language.worker': 'site/language.worker.js',
  },
  outdir: 'dist', bundle: true, format: 'esm', splitting: true,
  target: 'es2022', minify: true, sourcemap: true,
  loader: { '.ttf': 'file' }, assetNames: 'assets/[name]-[hash]',
});
await copyFile('site/styles.css', 'dist/styles.css');
await writeFile('dist/index.html', (await readFile('site/index.html', 'utf8')).replaceAll(/"\.\/(app\.js|app\.css|styles\.css)"/g, `"./$1?v=${id}"`));

// Clean dist/examples before repopulating and embed example sources into
// dist/examples/examples.json so the browser loads all examples in 1 fetch.
await rm('dist/examples', { recursive: true, force: true });
await mkdir('dist/examples', { recursive: true });
await cp('../compiler/examples', 'dist/examples', { recursive: true });
const manifest = JSON.parse(await readFile('site/examples.json', 'utf8'));
const embedded = {
  ...manifest,
  examples: await Promise.all(manifest.examples.map(async example => ({
    ...example,
    source: await readFile(`../compiler/examples/${example.file}`, 'utf8'),
  }))),
};
await writeFile('dist/examples/examples.json', JSON.stringify(embedded));
console.log(`Built Monaco, the language worker, and the simulator workbench in web/dist (build ${id}).`);
