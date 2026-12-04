'use strict';

const fs = require('node:fs/promises');
const path = require('node:path');
const crypto = require('node:crypto');
const { TextDecoder } = require('node:util');

const EXTENSIONS = new Set(['.py', '.html', '.pyc', '.js', '.c', '.mjs', '.m', '.h']);
const MAX_TEXT_BYTES = 8 * 1024 * 1024;
const PREVIEW_BYTES = 64 * 1024;

function hash(bytes) {
  return crypto.createHash('sha256').update(bytes).digest('hex');
}

function hexPreview(bytes) {
  const rows = [];
  for (let offset = 0; offset < bytes.length; offset += 16) {
    const slice = bytes.subarray(offset, offset + 16);
    const hex = Array.from(slice, byte => byte.toString(16).padStart(2, '0')).join(' ').padEnd(47);
    const ascii = Array.from(slice, byte => byte >= 32 && byte <= 126 ? String.fromCharCode(byte) : '.').join('');
    rows.push(`${offset.toString(16).padStart(8, '0')}  ${hex}  |${ascii}|`);
  }
  return rows.join('\n');
}

async function readBytes(handle, length) {
  const bytes = Buffer.alloc(length);
  let offset = 0;
  while (offset < length) {
    const { bytesRead } = await handle.read(bytes, offset, length - offset, offset);
    if (!bytesRead) break;
    offset += bytesRead;
  }
  return bytes.subarray(0, offset);
}

async function loadDocument(filename) {
  const extension = path.extname(filename).toLowerCase();
  if (!EXTENSIONS.has(extension)) throw new Error('Unsupported file type. Choose .py, .html, .pyc, .js, .c, .mjs, .m or .h.');
  const resolved = await fs.realpath(filename);
  const handle = await fs.open(resolved, 'r');
  try {
    const before = await handle.stat();
    if (!before.isFile()) throw new Error('Choose a regular file.');
    const binary = extension === '.pyc';
    if (!binary && before.size > MAX_TEXT_BYTES) throw new Error('Text files must be 8 MiB or smaller.');
    const bytes = await readBytes(handle, binary ? Math.min(before.size, PREVIEW_BYTES) : before.size + 1);
    const after = await handle.stat();
    if (before.size !== after.size || before.mtimeMs !== after.mtimeMs || (!binary && bytes.length !== before.size)) {
      throw new Error('The file changed while it was being opened. Try again.');
    }
    const base = { path: resolved, name: path.basename(filename), extension, size: before.size };
    if (binary) {
      return { ...base, editable: false, text: hexPreview(bytes), reason: 'Compiled Python bytecode is shown as a read-only hex preview.',
        previewTruncated: before.size > bytes.length };
    }
    let text;
    const bom = bytes.length >= 3 && bytes[0] === 0xef && bytes[1] === 0xbb && bytes[2] === 0xbf;
    try {
      text = new TextDecoder('utf-8', { fatal: true, ignoreBOM: true }).decode(bom ? bytes.subarray(3) : bytes);
    } catch {
      return { ...base, editable: false, text: hexPreview(bytes.subarray(0, PREVIEW_BYTES)),
        reason: 'This file is not valid UTF-8, so it is shown as a read-only hex preview.', previewTruncated: bytes.length > PREVIEW_BYTES };
    }
    if (text.includes('\0')) {
      return { ...base, editable: false, text: hexPreview(bytes.subarray(0, PREVIEW_BYTES)),
        reason: 'This file contains binary data, so it is shown as a read-only hex preview.', previewTruncated: bytes.length > PREVIEW_BYTES };
    }
    const crlf = /\r\n/.test(text);
    const lf = /(^|[^\r])\n/.test(text);
    const cr = /\r(?!\n)/.test(text);
    if (Number(crlf) + Number(lf) + Number(cr) > 1) {
      return { ...base, editable: false, text, reason: 'Mixed line endings are read-only to avoid changing the file.', previewTruncated: false };
    }
    return { ...base, editable: true, text: text.replace(/\r\n|\r/g, '\n'),
      lineEnding: crlf ? '\r\n' : cr ? '\r' : '\n', bom, digest: hash(bytes), mode: before.mode & 0o777 };
  } finally {
    await handle.close();
  }
}

async function saveDocument(document, text, destination = document.path, overwrite = false) {
  if (!document.editable) throw new Error('This file is read-only.');
  if (typeof text !== 'string' || text.includes('\0')) throw new Error('Text cannot contain NUL characters.');
  if (!EXTENSIONS.has(path.extname(destination).toLowerCase()) || path.extname(destination).toLowerCase() === '.pyc') {
    throw new Error('Choose a supported text-file extension.');
  }
  const encoded = Buffer.from(text.replace(/\r\n|\r/g, '\n').replace(/\n/g, document.lineEnding), 'utf8');
  const bytes = document.bom ? Buffer.concat([Buffer.from([0xef, 0xbb, 0xbf]), encoded]) : encoded;
  if (bytes.length > MAX_TEXT_BYTES) throw new Error('Text files must be 8 MiB or smaller.');
  const sameFile = destination === document.path;
  if (sameFile) {
    const current = await loadDocument(document.path);
    if (!current.editable || current.digest !== document.digest) throw new Error('The file changed on disk. Reopen it or use Save As.');
  } else if (!overwrite) {
    throw new Error('Choose Save As to write another file.');
  }
  const temporary = path.join(path.dirname(destination), `.vektkove-${crypto.randomBytes(12).toString('hex')}.tmp`);
  let created = false;
  try {
    const handle = await fs.open(temporary, 'wx', document.mode);
    created = true;
    try { await handle.chmod(document.mode); await handle.writeFile(bytes); await handle.sync(); } finally { await handle.close(); }
    await fs.rename(temporary, destination);
    created = false;
  } finally {
    if (created) await fs.unlink(temporary);
  }
  return loadDocument(destination);
}

module.exports = { EXTENSIONS, MAX_TEXT_BYTES, PREVIEW_BYTES, loadDocument, saveDocument };
