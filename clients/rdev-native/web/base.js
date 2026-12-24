// RDev mounts the native viewer under /native-desktop/<device>/.
// __trBasePath is injected by the RDev proxy; standalone TailRemote leaves it unset.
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
