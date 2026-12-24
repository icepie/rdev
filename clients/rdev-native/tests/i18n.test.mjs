import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { SUPPORTED_LOCALES } from '../web/i18n.js';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const I18N_PACKS_DIR = path.resolve(__dirname, '../web/i18n');

test('all 8 external locale JSON packs exist and contain valid non-empty string entries', () => {
  const externalLocales = SUPPORTED_LOCALES.filter((lang) => lang !== 'en');
  assert.equal(externalLocales.length, 8);

  const files = fs.readdirSync(I18N_PACKS_DIR).filter((f) => f.endsWith('.json')).sort();
  assert.deepEqual(
    files,
    externalLocales.map((lang) => `${lang}.json`).sort(),
  );

  for (const lang of externalLocales) {
    const packPath = path.join(I18N_PACKS_DIR, `${lang}.json`);
    const pack = JSON.parse(fs.readFileSync(packPath, 'utf8'));
    assert.ok(pack && typeof pack === 'object' && !Array.isArray(pack), `${lang}.json must be a JSON object`);

    const entries = Object.entries(pack);
    assert.ok(entries.length > 0, `${lang}.json must not be empty`);
    for (const [key, value] of entries) {
      assert.equal(typeof value, 'string', `${lang}.json key ${key} must map to a string`);
      assert.ok(value.trim().length > 0, `${lang}.json key ${key} must be non-empty`);
    }
    assert.ok(typeof pack['conn.connect'] === 'string' && pack['conn.connect'] !== 'conn.connect');
    assert.ok(typeof pack['stage.aria'] === 'string' && pack['stage.aria'] !== 'stage.aria');
  }
});
