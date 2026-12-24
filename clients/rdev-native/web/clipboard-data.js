export const hasHtmlMedia = (html) => /<(?:img|svg|picture|canvas|video|object)\b|data:image\//i.test(html);

export function mimeToExt(type) {
  const sub = String(type || '').toLowerCase().split('/')[1]?.split(';')[0]?.split('+')[0] || '';
  if (sub === 'jpeg') return 'jpg';
  if (/^[a-z0-9]+$/.test(sub)) return sub;
  return 'png';
}

export function extractClipboardData(dt) {
  if (!dt) return { kind: 'empty' };
  const rawFiles = Array.from(dt.files || []);
  if (!rawFiles.length && dt.items) {
    for (const item of dt.items) {
      if (item.kind === 'file') {
        const f = item.getAsFile();
        if (f) rawFiles.push(f);
      }
    }
  }
  if (rawFiles.length) {
    const ts = Date.now();
    const files = rawFiles.map((file, i) => {
      if (file.name && file.name.trim()) return file;
      const ext = mimeToExt(file.type);
      const suffix = rawFiles.length > 1 ? `-${i + 1}` : '';
      return new File([file], `clipboard-${ts}${suffix}.${ext}`, {
        type: file.type,
        lastModified: file.lastModified,
      });
    });
    return { kind: 'files', files };
  }
  const html = dt.getData('text/html');
  const text = dt.getData('text/plain');
  if (html && (hasHtmlMedia(html) || !text)) return { kind: 'html', html, text };
  if (text) return { kind: 'text', text };
  return { kind: 'empty' };
}

export function copyTextViaExecCommand(text) {
  if (typeof document === 'undefined' || typeof document.execCommand !== 'function' || typeof document.createElement !== 'function') {
    return false;
  }
  const ta = document.createElement('textarea');
  ta.value = text;
  ta.setAttribute?.('readonly', '');
  ta.style.cssText = 'position:fixed;left:-9999px;top:0;width:1px;height:1px;opacity:0;pointer-events:none;font-size:16px';
  document.body.append(ta);
  ta.focus?.({ preventScroll: true });
  ta.select?.();
  ta.setSelectionRange?.(0, text.length);
  let ok = false;
  try {
    ok = Boolean(document.execCommand('copy'));
  } catch {}
  ta.value = '';
  ta.remove?.();
  return ok;
}

export async function copyTextToClipboard(text) {
  if (typeof navigator !== 'undefined' && navigator.clipboard?.writeText) {
    try {
      await navigator.clipboard.writeText(text);
      return true;
    } catch {}
  }
  return copyTextViaExecCommand(text);
}
