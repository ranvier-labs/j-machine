const symbolCache = new WeakMap();

function displaySymbols(info) {
  let cached = symbolCache.get(info);
  if (cached !== undefined) return cached;
  let base, widthAddress, heightAddress, frameAddress, allocated = 0;
  for (const g of info.globals ?? []) {
    if (g.name === 'display_pixels[0]') base = g.address;
    else if (g.name === 'display_width[0]') widthAddress = g.address;
    else if (g.name === 'display_height[0]') heightAddress = g.address;
    else if (g.name === 'display_frame[0]') frameAddress = g.address;
    if (/^display_pixels\[\d+\]$/.test(g.name)) allocated++;
  }
  cached = (base !== undefined && widthAddress !== undefined && heightAddress !== undefined)
    ? { base, widthAddress, heightAddress, frameAddress, allocated }
    : null;
  symbolCache.set(info, cached);
  return cached;
}

export function framebufferLayout(info, simulator, node = 0) {
  const symbols = displaySymbols(info);
  if (!symbols) return null;
  const integer = addr => {
    const value = simulator.peek(node, addr);
    return value >> 32n === 1n ? Number(value & 0xffffffffn) : 0;
  };
  const width = integer(symbols.widthAddress), height = integer(symbols.heightAddress);
  if (width < 1 || height < 1 || width > 256 || height > 256 || width * height > 16384 || width * height > symbols.allocated) return null;
  return {
    node,
    base: symbols.base,
    width,
    height,
    frame: symbols.frameAddress === undefined ? null : integer(symbols.frameAddress),
  };
}

export function readFramebuffer(info, simulator, node = 0, palette = 'rgb') {
  const layout = framebufferLayout(info, simulator, node);
  if (!layout) return null;
  const count = layout.width * layout.height;
  const pixels = new Uint8ClampedArray(count * 4);
  const words = new Array(count);
  const gray = palette === 'gray';

  if (typeof simulator.peekRange === 'function') {
    const { low, high } = simulator.peekRange(node, layout.base, count);
    for (let i = 0; i < count; i++) {
      const lo = low[i] >>> 0;
      const hi = high[i] >>> 0;
      words[i] = (BigInt(hi) << 32n) | BigInt(lo);
      const off = i * 4;
      if (hi !== 1) {
        pixels[off] = 190; pixels[off + 1] = 90; pixels[off + 2] = 180; pixels[off + 3] = 255;
      } else if (gray) {
        const v = lo & 255;
        pixels[off] = v; pixels[off + 1] = v; pixels[off + 2] = v; pixels[off + 3] = 255;
      } else {
        pixels[off] = (lo >>> 16) & 255;
        pixels[off + 1] = (lo >>> 8) & 255;
        pixels[off + 2] = lo & 255;
        pixels[off + 3] = 255;
      }
    }
    return { ...layout, pixels, words };
  }

  for (let i = 0; i < count; i++) {
    const word = simulator.peek(node, layout.base + i);
    words[i] = word;
    const off = i * 4;
    if (word >> 32n !== 1n) {
      pixels[off] = 190; pixels[off + 1] = 90; pixels[off + 2] = 180; pixels[off + 3] = 255;
    } else {
      const data = Number(word & 0xffffffffn) >>> 0;
      if (gray) {
        const v = data & 255;
        pixels[off] = v; pixels[off + 1] = v; pixels[off + 2] = v; pixels[off + 3] = 255;
      } else {
        pixels[off] = (data >>> 16) & 255;
        pixels[off + 1] = (data >>> 8) & 255;
        pixels[off + 2] = data & 255;
        pixels[off + 3] = 255;
      }
    }
  }
  return { ...layout, pixels, words };
}
