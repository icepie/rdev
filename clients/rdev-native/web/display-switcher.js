const SVG_NS = 'http://www.w3.org/2000/svg';

export const MAX_INLINE_DISPLAYS = 4;

export function formatDisplayTooltip(display) {
  const name = display?.name || '';
  const w = Number(display?.width);
  const h = Number(display?.height);
  if (w > 0 && h > 0) return name ? `${name} · ${w} × ${h}` : `${w} × ${h}`;
  return name;
}

export function shouldShowInlineSwitcher(displays, phoneViewer = false) {
  return !phoneViewer && Array.isArray(displays) && displays.length >= 2 && displays.length <= MAX_INLINE_DISPLAYS;
}

function createDisplayIcon(isVirtual) {
  const svg = document.createElementNS(SVG_NS, 'svg');
  svg.setAttribute('class', 'icon');
  svg.setAttribute('viewBox', '0 0 16 16');
  svg.setAttribute('fill', 'none');
  svg.setAttribute('stroke', 'currentColor');
  svg.setAttribute('stroke-width', '1.5');
  svg.setAttribute('stroke-linecap', 'round');
  svg.setAttribute('stroke-linejoin', 'round');
  svg.setAttribute('aria-hidden', 'true');

  const rect = document.createElementNS(SVG_NS, 'rect');
  rect.setAttribute('x', '1.75');
  rect.setAttribute('y', '2.5');
  rect.setAttribute('width', '12.5');
  rect.setAttribute('height', '8.5');
  rect.setAttribute('rx', '1.5');
  if (isVirtual) rect.setAttribute('stroke-dasharray', '2.4 2.1');

  const stand = document.createElementNS(SVG_NS, 'path');
  stand.setAttribute('d', 'M5.5 13.75h5M8 11v2.75');

  svg.append(rect, stand);
  return svg;
}

export function installDisplaySwitcher({
  toolbar,
  container,
  items,
  moreButton,
  getHost,
  getDisplay,
  phoneViewer = false,
  onSelectDisplay,
  onOpenPanel,
  onClosePanel,
  restoreStageFocus,
  getMoreLabel,
}) {
  let lastSignature = '';

  if (moreButton) {
    moreButton.onclick = () => onOpenPanel?.(moreButton);
  }

  function refresh() {
    const displays = getHost()?.displays || [];
    const activeId = getDisplay()?.id ?? null;
    if (moreButton && getMoreLabel) {
      const label = getMoreLabel();
      moreButton.title = label;
      moreButton.setAttribute('aria-label', label);
    }

    const visible = Boolean(activeId) && shouldShowInlineSwitcher(displays, phoneViewer);
    toolbar.classList.toggle('has-quick-displays', visible);
    container.hidden = !visible;

    if (!visible) {
      if (lastSignature) {
        items.replaceChildren();
        lastSignature = '';
      }
      return false;
    }

    const signature = displays
      .map((d) => `${d.id}\0${d.name || ''}\0${d.width || 0}x${d.height || 0}\0${d.isVirtual ? 1 : 0}`)
      .join('\n');

    if (signature !== lastSignature) {
      const buttons = displays.map((d, index) => {
        const button = document.createElement('button');
        button.type = 'button';
        button.className = 'disp-item';
        button.dataset.displayId = d.id;
        button.dataset.virtual = d.isVirtual ? 'true' : 'false';
        const tooltip = formatDisplayTooltip(d);
        if (tooltip) {
          button.title = tooltip;
          button.setAttribute('aria-label', tooltip);
        }
        const num = document.createElement('span');
        num.textContent = String(index + 1);
        button.append(createDisplayIcon(Boolean(d.isVirtual)), num);
        button.onclick = () => {
          const live = (getHost()?.displays || []).find((item) => item.id === d.id);
          if (!live) return;
          if (live.id === getDisplay()?.id) {
            onOpenPanel?.(moreButton);
            return;
          }
          onClosePanel?.();
          onSelectDisplay?.(live);
          restoreStageFocus?.(button);
        };
        return button;
      });
      items.replaceChildren(...buttons);
      lastSignature = signature;
    }

    for (const button of items.children) {
      const isCurrent = button.dataset?.displayId === activeId;
      button.classList.toggle('active', isCurrent);
      if (isCurrent) button.setAttribute('aria-current', 'true');
      else button.removeAttribute('aria-current');
    }
    return true;
  }

  return { refresh };
}
