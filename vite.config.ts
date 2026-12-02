import { defineConfig, type Plugin } from 'vite';
import { resolve } from 'node:path';
import { mkdir, readdir, readFile, rm, writeFile } from 'node:fs/promises';
import { brotliCompressSync, constants, gzipSync } from 'node:zlib';
import tailwindcss from '@tailwindcss/vite';
import react from '@vitejs/plugin-react';

const FLAG_ICONS_DIR = resolve(import.meta.dirname, 'node_modules/flag-icons/flags/4x3');

// Serves offline 4:3 SVG country flags at /flags/<cc>.svg in dev and emits
// precompressed .svg.gz/.svg.br sidecars during build (zero JS bundle impact).
function flagIconsPlugin(): Plugin {
  return {
    name: 'flag-icons-assets',
    configureServer(server) {
      server.middlewares.use(async (req, res, next) => {
        const match = req.url?.match(/^\/flags\/([a-z]{2})\.svg(?:\?.*)?$/);
        if (!match) return next();
        try {
          const svg = await readFile(resolve(FLAG_ICONS_DIR, `${match[1]}.svg`));
          res.setHeader('Content-Type', 'image/svg+xml');
          res.setHeader('Cache-Control', 'public, max-age=86400');
          res.end(svg);
        } catch {
          next();
        }
      });
    },
    async writeBundle(output) {
      if (!output.dir) return;
      const entries = await readdir(FLAG_ICONS_DIR);
      const outFlagsDir = resolve(output.dir, 'flags');
      await mkdir(outFlagsDir, { recursive: true });
      await Promise.all(
        entries
          .filter((name) => /^[a-z]{2}\.svg$/.test(name))
          .map(async (name) => {
            const data = await readFile(resolve(FLAG_ICONS_DIR, name));
            const gz = gzipSync(data, { level: 9 });
            const br = brotliCompressSync(data, {
              params: { [constants.BROTLI_PARAM_QUALITY]: 11 },
            });
            if (br.length < data.length) {
              await writeFile(resolve(outFlagsDir, `${name}.br`), br);
            }
            if (gz.length < data.length) {
              await writeFile(resolve(outFlagsDir, `${name}.gz`), gz);
            } else {
              await writeFile(resolve(outFlagsDir, name), data);
            }
          }),
      );
    },
  };
}

// Emit portable sidecars into the actual output directory, including --outDir
// overrides. Go embeds these as ordinary files; production needs no compressor.
// Once the gzip sidecar exists the original is dropped: it dominated the
// embedded binary, and the server rebuilds it for the rare identity request.
function precompressedAssets(): Plugin {
  return {
    name: 'precompressed-assets',
    apply: 'build',
    async writeBundle(output, bundle) {
      if (!output.dir) throw new Error('Static compression requires an output directory');
      await Promise.all(Object.values(bundle).map(async (entry) => {
        if (!/\.(?:html|css|m?js|json|svg|xml|txt|wasm)$/.test(entry.fileName)) return;
        const source = entry.type === 'chunk' ? entry.code : entry.source;
        const data = typeof source === 'string' ? Buffer.from(source) : source;
        const representations = [
          ['gz', gzipSync(data, { level: 9 })],
          ['br', brotliCompressSync(data, {
            params: { [constants.BROTLI_PARAM_QUALITY]: 11 },
          })],
        ] as const;
        const written = await Promise.all(representations.map(async ([suffix, compressed]) => {
          if (compressed.length < data.length) {
            await writeFile(resolve(output.dir!, `${entry.fileName}.${suffix}`), compressed);
            return suffix;
          }
          return null;
        }));
        if (written.includes('gz')) await rm(resolve(output.dir!, entry.fileName));
      }));
    },
  };
}

export default defineConfig({
  root: 'web',
  base: '/',
  plugins: [react(), tailwindcss(), precompressedAssets(), flagIconsPlugin()],
  build: {
    outDir: '../internal/server/static',
    emptyOutDir: true,
    sourcemap: false,
    rolldownOptions: {
      output: {
        // The server's immutable policy recognizes this exact hash shape.
        entryFileNames: 'assets/[name]-[hash:8].js',
        chunkFileNames: 'assets/[name]-[hash:8].js',
        assetFileNames: 'assets/[name]-[hash:8][extname]',
        // Keep the framework hash stable across application-only releases.
        codeSplitting: { groups: [{ name: 'framework', test: /node_modules\/(?:react|react-dom|scheduler)\// }] },
      },
      input: {
        app: resolve(import.meta.dirname, 'web/app.html')
      }
    }
  }
});
