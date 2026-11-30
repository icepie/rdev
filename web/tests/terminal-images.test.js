import { deflateSync } from 'node:zlib';
import { JSDOM } from 'jsdom';
import { afterEach, beforeEach, describe, expect, it } from 'vitest';
import { createKittyImageWriter, parseParams, mimeFor } from '../ui/lib/terminal-images.ts';

const ESC = '\x1b';
const ST = ESC + '\\';
const PNG_1X1 = 'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+/p9sAAAAASUVORK5CYII=';

let dom;
let prevGlobals;

beforeEach(() => {
  dom = new JSDOM('<!doctype html><html><body><div id="term"><div class="xterm-rows"><div></div></div></div></body></html>', {
    url: 'https://rdev.test/',
    pretendToBeVisual: true
  });
  prevGlobals = {
    document: globalThis.document,
    window: globalThis.window,
    DecompressionStream: globalThis.DecompressionStream,
    Response: globalThis.Response,
    Blob: globalThis.Blob
  };
  globalThis.document = dom.window.document;
  globalThis.window = dom.window;
  globalThis.window.DecompressionStream = prevGlobals.DecompressionStream;
  globalThis.window.Response = prevGlobals.Response;
  globalThis.window.Blob = prevGlobals.Blob;
});

afterEach(() => {
  globalThis.document = prevGlobals.document;
  globalThis.window = prevGlobals.window;
});

function fakeTerm() {
  const writes = [];
  const element = dom.window.document.getElementById('term');
  Object.defineProperty(element.querySelector('.xterm-rows > div'), 'getBoundingClientRect', {
    value: () => ({ width: 800, height: 20 })
  });
  return {
    cols: 80,
    element,
    buffer: { active: { cursorX: 2, cursorY: 3 } },
    write: text => writes.push(text),
    writes
  };
}

async function waitForImageSrc(img) {
  for (let i = 0; i < 30; i++) {
    if (img.src) return img.src;
    await new Promise(resolve => setTimeout(resolve, 10));
  }
  return img.src;
}

describe('createKittyImageWriter', () => {
  it('passes ordinary terminal output through unchanged', () => {
    const term = fakeTerm();
    const writer = createKittyImageWriter(term);

    writer.write(new TextEncoder().encode('hello'));
    writer.write(' world');

    expect(term.writes.join('')).toBe('hello world');
    expect(term.element.querySelector('.rdev-kitty-image-layer')).toBeNull();
  });

  it('renders Kitty inline image data at the terminal cursor', async () => {
    const term = fakeTerm();
    const writer = createKittyImageWriter(term);

    writer.write(`before${ESC}_Ga=T,f=100,c=4,r=2;${PNG_1X1}${ST}after`);

    const img = term.element.querySelector('.rdev-kitty-image-layer img');
    expect(term.writes.join('')).toBe('before\n\nafter');
    expect(img).not.toBeNull();
    expect(await waitForImageSrc(img)).toBe(`data:image/png;base64,${PNG_1X1}`);
    expect(img.style.left).toBe('20px');
    expect(img.style.top).toBe('60px');
    expect(img.style.width).toBe('40px');
    expect(img.style.height).toBe('40px');
  });

  it('reassembles Kitty chunks and incomplete websocket frames', async () => {
    const term = fakeTerm();
    const writer = createKittyImageWriter(term);
    const partA = PNG_1X1.slice(0, 24);
    const partB = PNG_1X1.slice(24);

    writer.write(`${ESC}_Ga=T,f=100,i=42,m=1;${partA}${ST}`);
    writer.write(`${ESC}_Gm=0;${partB}${ST}`);

    const img = term.element.querySelector('.rdev-kitty-image-layer img');
    expect(img).not.toBeNull();
    expect(await waitForImageSrc(img)).toBe(`data:image/png;base64,${PNG_1X1}`);
    expect(term.writes.join('')).toBe('');
  });

  it('leaves split escape prefixes pending until the next frame', async () => {
    const term = fakeTerm();
    const writer = createKittyImageWriter(term);

    writer.write('text' + ESC);
    expect(term.writes.join('')).toBe('text');
    writer.write(`_Ga=T,f=101,s=9,v=7;${PNG_1X1}${ST}`);

    const img = term.element.querySelector('.rdev-kitty-image-layer img');
    expect(await waitForImageSrc(img)).toBe(`data:image/jpeg;base64,${PNG_1X1}`);
    expect(img.style.width).toBe('9px');
    expect(img.style.height).toBe('7px');
  });

  it('decodes zlib-compressed Kitty image payloads', async () => {
    const term = fakeTerm();
    const writer = createKittyImageWriter(term);
    const compressed = deflateSync(Buffer.from(PNG_1X1, 'base64')).toString('base64');

    writer.write(`${ESC}_Ga=T,f=100,o=z,s=8,v=8;${compressed}${ST}`);
    const img = term.element.querySelector('.rdev-kitty-image-layer img');

    expect(img).not.toBeNull();
    expect(await waitForImageSrc(img)).toBe(`data:image/png;base64,${PNG_1X1}`);
  });

  it('reports unsupported Kitty path mode and oversized sequences', () => {
    const term = fakeTerm();
    const writer = createKittyImageWriter(term, { maxSequence: 8 });

    writer.write(`${ESC}_Gt=f;${PNG_1X1}${ST}`);
    writer.write(`${ESC}_Ga=T;this-is-too-long`);

    const output = term.writes.join('');
    expect(output).toContain('kitty image path mode is not supported yet');
    expect(output).toContain('kitty image sequence too large');
  });

  it('fits unicode-placeholder Kitty images to the placeholder grid', async () => {
    const term = fakeTerm();
    const writer = createKittyImageWriter(term);
    const placeholder = String.fromCodePoint(0x10eeee);

    writer.write(`${ESC}_Ga=T,f=100,U=1,i=42;${PNG_1X1}${ST}`);
    writer.write(`${ESC}[2;51H${placeholder}${placeholder}${placeholder}${ESC}[3;51H${placeholder}${placeholder}${placeholder}`);

    const img = term.element.querySelector('.rdev-kitty-image-layer img');
    expect(img).not.toBeNull();
    expect(await waitForImageSrc(img)).toBe(`data:image/png;base64,${PNG_1X1}`);
    expect(img.style.left).toBe('500px');
    expect(img.style.top).toBe('20px');
    expect(img.style.width).toBe('30px');
    expect(img.style.height).toBe('40px');
  });

  it('deletes rendered Kitty images when requested', async () => {
    const term = fakeTerm();
    const writer = createKittyImageWriter(term);

    writer.write(`${ESC}_Ga=T,f=100,i=42;${PNG_1X1}${ST}`);
    expect(term.element.querySelectorAll('.rdev-kitty-image-layer img')).toHaveLength(1);

    writer.write(`${ESC}_Ga=d,i=42${ST}`);
    expect(term.element.querySelectorAll('.rdev-kitty-image-layer img')).toHaveLength(0);

    writer.write(`${ESC}_Ga=T,f=100,i=1;${PNG_1X1}${ST}`);
    writer.write(`${ESC}_Ga=T,f=100,i=2;${PNG_1X1}${ST}`);
    expect(term.element.querySelectorAll('.rdev-kitty-image-layer img')).toHaveLength(2);

    writer.write(`${ESC}_Gq=2,a=d,d=A${ST}`);
    expect(term.element.querySelectorAll('.rdev-kitty-image-layer img')).toHaveLength(0);
  });

  it('exposes parser helpers for automated protocol assertions', () => {
    expect(parseParams('a=T,f=102,c=3')).toEqual({ a: 'T', f: '102', c: '3' });
    expect(mimeFor({ f: '102' })).toBe('image/gif');
  });

  it('tracks pending state, enforces chunked maxSequence, and clears state on reset()', () => {
    const term = fakeTerm();
    const writer = createKittyImageWriter(term, { maxSequence: 48, maxStorage: 2 });

    expect(writer.hasPending()).toBe(false);
    writer.write(`${ESC}_Ga=T,f=100,i=7,m=1;12345678901234567890`);
    expect(writer.hasPending()).toBe(true);
    writer.write(`${ST}`);
    expect(writer.hasPending()).toBe(true);

    // Second chunk pushes accumulated payload over maxSequence (48 bytes)
    writer.write(`${ESC}_Gm=1,i=7;123456789012345678901234567890${ST}`);
    expect(term.writes.join('')).toContain('too large');
    expect(writer.hasPending()).toBe(false);

    writer.write(`${ESC}_Ga=T,f=100,i=9;${PNG_1X1.slice(0, 16)}`);
    expect(writer.hasPending()).toBe(true);
    writer.reset();
    expect(writer.hasPending()).toBe(false);
  });
});
