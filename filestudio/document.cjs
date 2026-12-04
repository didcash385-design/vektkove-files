'use strict';

const fs = require('node:fs/promises');
const path = require('node:path');
const crypto = require('node:crypto');
const { EXTENSIONS, MAX_TEXT_BYTES, PREVIEW_BYTES, inspect, encode } = require('./file-format.js');

function hash(bytes) {
  return crypto.createHash('sha256').update(bytes).digest('hex');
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
    const content = inspect(bytes, extension, before.size);
    return content.editable ? { ...base, ...content, digest: hash(bytes), mode: before.mode & 0o777 } : { ...base, ...content };
  } finally {
    await handle.close();
  }
}

async function saveDocument(document, text, destination = document.path, overwrite = false) {
  if (!document.editable) throw new Error('This file is read-only.');
  if (!EXTENSIONS.has(path.extname(destination).toLowerCase()) || path.extname(destination).toLowerCase() === '.pyc') {
    throw new Error('Choose a supported text-file extension.');
  }
  destination = path.join(await fs.realpath(path.dirname(destination)), path.basename(destination));
  const bytes = encode(text, document);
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
