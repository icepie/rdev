import test from 'node:test';
import assert from 'node:assert/strict';
import { getClientId } from '../web/api.js';

function makeStorage(initial = {}) {
  const map = new Map(Object.entries(initial));
  return {
    getItem: (k) => (map.has(k) ? map.get(k) : null),
    setItem: (k, v) => map.set(k, String(v)),
    _map: map,
  };
}

test('getClientId generates and persists a stable per-device id', () => {
  const storage = makeStorage();
  const first = getClientId(storage);
  assert.match(first, /^[a-zA-Z0-9_-]{8,64}$/);
  assert.equal(storage._map.get('tailremote.clientId'), first);
  assert.equal(getClientId(storage), first);
});

test('getClientId regenerates when stored value is invalid', () => {
  const storage = makeStorage({ 'tailremote.clientId': 'bad value!' });
  const fresh = getClientId(storage);
  assert.match(fresh, /^[a-zA-Z0-9_-]{8,64}$/);
  assert.notEqual(fresh, 'bad value!');
  assert.equal(storage._map.get('tailremote.clientId'), fresh);
});

test('getClientId falls back cleanly when storage throws', () => {
  const throwing = {
    getItem() { throw new Error('denied'); },
    setItem() { throw new Error('denied'); },
  };
  const id = getClientId(throwing);
  assert.match(id, /^[a-zA-Z0-9_-]{8,64}$/);
});

test('getClientId falls back cleanly when global localStorage getter throws', () => {
  const desc = Object.getOwnPropertyDescriptor(globalThis, 'localStorage');
  Object.defineProperty(globalThis, 'localStorage', {
    configurable: true,
    get() { throw new Error('security error'); },
  });
  try {
    const first = getClientId();
    const second = getClientId();
    assert.match(first, /^[a-zA-Z0-9_-]{8,64}$/);
    assert.equal(second, first);
  } finally {
    if (desc) Object.defineProperty(globalThis, 'localStorage', desc);
    else delete globalThis.localStorage;
  }
});
