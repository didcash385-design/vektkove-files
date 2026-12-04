'use strict';

const FileStudioFormat = (() => {
  const EXTENSIONS = new Set(['.py', '.html', '.pyc', '.js', '.c', '.mjs', '.m', '.h']);
  const MAX_TEXT_BYTES = 8 * 1024 * 1024;
  const PREVIEW_BYTES = 64 * 1024;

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

  function inspect(bytes, extension, size) {
    if (extension === '.pyc') {
      return { editable: false, text: hexPreview(bytes), reason: 'Compiled Python bytecode is shown as a read-only hex preview.',
        previewTruncated: size > bytes.length };
    }
    const bom = bytes.length >= 3 && bytes[0] === 0xef && bytes[1] === 0xbb && bytes[2] === 0xbf;
    let text;
    try {
      text = new TextDecoder('utf-8', { fatal: true, ignoreBOM: true }).decode(bom ? bytes.subarray(3) : bytes);
    } catch (error) {
      if (!(error instanceof TypeError)) throw error;
      return { editable: false, text: hexPreview(bytes.subarray(0, PREVIEW_BYTES)),
        reason: 'This file is not valid UTF-8, so it is shown as a read-only hex preview.', previewTruncated: bytes.length > PREVIEW_BYTES };
    }
    if (text.includes('\0')) {
      return { editable: false, text: hexPreview(bytes.subarray(0, PREVIEW_BYTES)),
        reason: 'This file contains binary data, so it is shown as a read-only hex preview.', previewTruncated: bytes.length > PREVIEW_BYTES };
    }
    const crlf = /\r\n/.test(text);
    const lf = /(^|[^\r])\n/.test(text);
    const cr = /\r(?!\n)/.test(text);
    if (Number(crlf) + Number(lf) + Number(cr) > 1) {
      return { editable: false, text, reason: 'Mixed line endings are read-only to avoid changing the file.', previewTruncated: false };
    }
    return { editable: true, text: text.replace(/\r\n|\r/g, '\n'), lineEnding: crlf ? '\r\n' : cr ? '\r' : '\n', bom };
  }

  function encode(text, document) {
    if (typeof text !== 'string' || text.includes('\0')) throw new Error('Text cannot contain NUL characters.');
    const encoded = new TextEncoder().encode(text.replace(/\r\n|\r/g, '\n').replace(/\n/g, document.lineEnding));
    const bytes = new Uint8Array(encoded.length + (document.bom ? 3 : 0));
    if (document.bom) bytes.set([0xef, 0xbb, 0xbf]);
    bytes.set(encoded, document.bom ? 3 : 0);
    if (bytes.length > MAX_TEXT_BYTES) throw new Error('Text files must be 8 MiB or smaller.');
    return bytes;
  }
  return { EXTENSIONS, MAX_TEXT_BYTES, PREVIEW_BYTES, inspect, encode };
})();

if (typeof module !== 'undefined') module.exports = FileStudioFormat;
