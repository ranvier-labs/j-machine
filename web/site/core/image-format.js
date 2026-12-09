// Shared parser for J-Machine tagged-word memory images (.image).
// Format: `<NODE|*> <HEX_ADDR> <HEX_WORD> [# annotation]`

const NODE_PATTERN = /^\d+$/;
const HEX_PATTERN = /^[0-9a-f]+$/i;
const SOURCE_ANNOTATION = /\|\s*@source\s+(\d+):(\d+)$/;
const GLOBAL_ANNOTATION = /^global\s+(.+)\[(\d+)\]$/;

export function parseImageRecords(imageText, physicalNodes = 2) {
  if (typeof imageText !== 'string') throw new Error('Image must be a string.');
  const words = [];
  const lines = imageText.split(/\r?\n/);
  for (let index = 0; index < lines.length; index++) {
    const line = lines[index].split('#', 1)[0].trim();
    if (!line) continue;
    const fields = line.split(/\s+/);
    if (fields.length !== 3) {
      throw new Error(`image line ${index + 1}: expected NODE ADDRESS WORD`);
    }
    const [nodeText, addressText, valueText] = fields;
    if (nodeText !== '*' && !NODE_PATTERN.test(nodeText)) {
      throw new Error(`image line ${index + 1}: invalid node "${nodeText}"`);
    }
    if (!HEX_PATTERN.test(addressText)) {
      throw new Error(`image line ${index + 1}: invalid address "${addressText}"`);
    }
    if (!HEX_PATTERN.test(valueText)) {
      throw new Error(`image line ${index + 1}: invalid word "${valueText}"`);
    }
    const address = Number.parseInt(addressText, 16);
    const value = BigInt(`0x${valueText}`);
    const node = nodeText === '*' ? null : Number.parseInt(nodeText, 10);
    if (!Number.isSafeInteger(address) || address < 0 || address > 0xfffff) {
      throw new Error(`image line ${index + 1}: address out of range`);
    }
    if (value < 0n || value > 0xfffffffffn) {
      throw new Error(`image line ${index + 1}: word out of range`);
    }
    if (node !== null && (!Number.isSafeInteger(node) || node < 0 || node >= physicalNodes)) {
      throw new Error(`image line ${index + 1}: node out of range`);
    }
    words.push({ node, address, value });
  }
  return words;
}

export function parseImage(imageText, physicalNodes = 2) {
  return parseImageRecords(imageText, physicalNodes).flatMap(word => word.node === null
    ? Array.from({ length: physicalNodes }, (_, node) => ({ ...word, node }))
    : [word]);
}

// Parses source-map and global-symbol annotations from node 0 / broadcast rows.
export function parseImageDebugInfo(imageText) {
  const locations = new Map(), lines = new Map(), words = new Map(), globals = [];
  if (typeof imageText !== 'string' || !imageText) {
    return { locations, lines, entries: new Map(), words, globals };
  }
  for (const row of imageText.split(/\r?\n/)) {
    const hash = row.indexOf('#');
    const body = (hash >= 0 ? row.slice(0, hash) : row).trim();
    if (!body) continue;
    const fields = body.split(/\s+/);
    if (fields.length !== 3) continue;
    const [nodeText, addressText, valueText] = fields;
    if (nodeText !== '0' && nodeText !== '*') continue;
    if (!HEX_PATTERN.test(addressText) || !HEX_PATTERN.test(valueText)) continue;
    const address = Number.parseInt(addressText, 16);
    const value = BigInt(`0x${valueText}`);
    if (!Number.isSafeInteger(address) || address < 0 || address > 0xfffff || value < 0n || value > 0xfffffffffn) continue;
    const annotation = hash >= 0 ? row.slice(hash + 1).trim() : '';
    const source = annotation.match(SOURCE_ANNOTATION);
    const entry = { address, value, annotation: annotation.replace(/\s*\|\s*@source\s+\d+:\d+$/, '') };
    if (source) {
      entry.line = Number(source[1]);
      entry.column = Number(source[2]);
      locations.set(address, entry);
      if (!lines.has(entry.line)) lines.set(entry.line, []);
      lines.get(entry.line).push(address);
    }
    words.set(address, entry);
    const global = annotation.match(GLOBAL_ANNOTATION);
    if (global) globals.push({ name: `${global[1]}[${global[2]}]`, address });
  }
  // A source breakpoint stops at the start of each contiguous region for its
  // line, including a leading literal load. It does not fire at every opcode.
  const entries = new Map();
  const ordered = [...locations.values()].sort((a, b) => a.address - b.address);
  let previous;
  for (const entry of ordered) {
    if (!previous || previous.line !== entry.line || previous.address + 1 !== entry.address) {
      if (!entries.has(entry.line)) entries.set(entry.line, []);
      entries.get(entry.line).push(entry.address);
    }
    previous = entry;
  }
  return { locations, lines, entries, words, globals };
}

export function findImageAddressLine(imageText, address) {
  if (typeof imageText !== 'string' || !Number.isInteger(address)) return 1;
  const rows = imageText.split(/\r?\n/);
  for (let i = 0; i < rows.length; i++) {
    const body = rows[i].split('#', 1)[0].trim();
    if (!body) continue;
    const fields = body.split(/\s+/);
    if (fields.length === 3 && (fields[0] === '0' || fields[0] === '*') && HEX_PATTERN.test(fields[1]) && Number.parseInt(fields[1], 16) === address) {
      return i + 1;
    }
  }
  return 1;
}
