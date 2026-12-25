// RDev mounts the NX viewer under /native-desktop/<device>/.
// The same assets also run directly from a native host.
export const isNX = true;
export const viewerName = 'NX';

function basePath() {
  return String(globalThis.__trBasePath || '').replace(/\/+$/, '');
}

export function appPath(path) {
  if (typeof path !== 'string' || !path.startsWith('/')) return path;
  const base = basePath();
  return base ? base + path : path;
}

export function appRoute(pathname = globalThis.location?.pathname || '/') {
  const base = basePath();
  if (!base) return pathname;
  if (pathname === base) return '/';
  if (pathname.startsWith(base + '/')) return pathname.slice(base.length);
  return pathname;
}
