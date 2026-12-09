export const hexAddress = value => value.toString(16).padStart(5, '0');
export function element(tag, className, text) {
  const node = document.createElement(tag); if (className) node.className = className;
  if (text !== undefined) node.textContent = text; return node;
}
export function button(label, title, run, className = '') {
  const node = element('button', className, label); node.type = 'button'; node.title = title; node.ariaLabel = title; node.onclick = run; return node;
}
export function syncCommandButton(node, ide, id, { label = false } = {}) {
  const state = ide.commandState(id); node.disabled = !state.enabled;
  if (label && state.label) node.textContent = state.label;
  const name = node.textContent.trim(), detail = state.reason || state.detail;
  const title = detail ? detail.toLowerCase().startsWith(name.toLowerCase()) ? detail : `${name}: ${detail}` : state.label || node.title;
  node.title = node.ariaLabel = `${title}${state.keys?.length ? ` (${state.keys.join(' / ')})` : ''}`;
  return state;
}

const elementObservers = new WeakMap();

function isHiddenRoot(root) {
  if (!root) return false;
  if (root.isConnected === false) return true;
  if (root.hidden) return true;
  if (typeof root.closest === 'function' && root.closest('[hidden]')) return true;
  return false;
}

export function flushObservers(root) {
  const list = elementObservers.get(root);
  if (!list) return;
  for (const catchUp of list) catchUp();
}

export function observe(ide, types, update, options = {}) {
  const root = options && typeof options === 'object' && 'root' in options ? options.root : null;
  let dirty = false;
  const render = () => {
    dirty = false;
    const active = typeof document !== 'undefined' ? document.activeElement : null;
    const frame = active?.closest?.('[data-window]');
    const identity = active?.dataset?.focusKey, label = active?.getAttribute?.('aria-label');
    update();
    if (frame?.isConnected && !active.isConnected) {
      const replacement = [...frame.querySelectorAll('button,input,select,[tabindex],summary')].find(e => identity ? e.dataset.focusKey === identity : label && e.getAttribute('aria-label') === label);
      replacement?.focus({ preventScroll: true });
    }
  };
  let pending = false, frame, timer;
  const flush = () => {
    if (!pending) return;
    pending = false;
    if (typeof cancelAnimationFrame === 'function') cancelAnimationFrame(frame);
    clearTimeout(timer);
    if (isHiddenRoot(root)) {
      dirty = true;
      return;
    }
    render();
  };
  const catchUp = () => {
    if (!dirty || isHiddenRoot(root)) return;
    render();
  };
  if (root) {
    let list = elementObservers.get(root);
    if (!list) { list = new Set(); elementObservers.set(root, list); }
    list.add(catchUp);
  }
  const unsubscribe = ide.on(types, () => {
    if (isHiddenRoot(root)) {
      dirty = true;
      return;
    }
    if (pending) return;
    pending = true;
    if (typeof requestAnimationFrame === 'function') frame = requestAnimationFrame(flush);
    // Background tabs may suspend animation frames while a build is still
    // completing. Keep their listener and accessible state current as well.
    timer = setTimeout(flush, 50);
  });
  render.flushIfDirty = catchUp;
  render.isDirty = () => dirty;
  render.dispose = () => {
    unsubscribe();
    if (typeof cancelAnimationFrame === 'function') cancelAnimationFrame(frame);
    clearTimeout(timer);
    elementObservers.get(root)?.delete(catchUp);
  };
  return render;
}
export function canvasContext(canvas) {
  const { width, height } = canvas.getBoundingClientRect();
  if (width < 1 || height < 1) return null;
  const scale = Math.min(devicePixelRatio || 1, 2), w = Math.round(width * scale), h = Math.round(height * scale);
  if (canvas.width !== w || canvas.height !== h) { canvas.width = w; canvas.height = h; }
  const ctx = canvas.getContext('2d'); ctx.setTransform(scale, 0, 0, scale, 0, 0); ctx.clearRect(0, 0, width, height);
  return { ctx, width, height };
}
export function parseAddress(value) {
  if (!/^(?:0x)?[0-9a-f]{1,5}$/i.test(value.trim())) throw new Error('Enter a hexadecimal address from 00000 to fffff.');
  return parseInt(value.replace(/^0x/i, ''), 16);
}
