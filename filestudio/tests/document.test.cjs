'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs/promises');
const path = require('node:path');
const os = require('node:os');
const { EXTENSIONS, MAX_TEXT_BYTES, PREVIEW_BYTES, loadDocument, saveDocument } = require('../document.cjs');

async function workspace(t) {
  const directory = await fs.mkdtemp(path.join(os.tmpdir(), 'file-studio-test-'));
  t.after(async () => {
    for (const name of await fs.readdir(directory)) await fs.unlink(path.join(directory, name));
    await fs.rmdir(directory);
  });
  return directory;
}

test('opens every requested extension and displays bytecode read-only', async t => {
  const directory = await workspace(t);
  for (const extension of EXTENSIONS) {
    const filename = path.join(directory, `test${extension}`);
    await fs.writeFile(filename, extension === '.pyc' ? Buffer.from([0, 1, 0xff]) : 'Hello\n');
    const doc = await loadDocument(filename);
    assert.equal(doc.editable, extension !== '.pyc');
    if (extension === '.pyc') assert.match(doc.text, /00 01 ff/);
    else assert.equal(doc.text, 'Hello\n');
  }
  await assert.rejects(loadDocument(path.join(directory, 'invalid.exe')), /Unsupported file type/);
});

test('preserves UTF-8 BOM and CRLF, and detects external edits', async t => {
  const directory = await workspace(t);
  const filename = path.join(directory, 'hello.py');
  await fs.writeFile(filename, Buffer.concat([Buffer.from([0xef, 0xbb, 0xbf]), Buffer.from('one\r\ntwo\r\n')]));
  let doc = await loadDocument(filename);
  assert.equal(doc.text, 'one\ntwo\n');
  doc = await saveDocument(doc, 'one\nthree\n');
  assert.deepEqual(await fs.readFile(filename), Buffer.concat([Buffer.from([0xef, 0xbb, 0xbf]), Buffer.from('one\r\nthree\r\n')]));
  await fs.writeFile(filename, 'externally changed');
  await assert.rejects(saveDocument(doc, 'my changes'), /changed on disk/);
  assert.equal(await fs.readFile(filename, 'utf8'), 'externally changed');
  if (process.platform !== 'win32') {
    const alias = path.join(directory, 'alias');
    await fs.symlink(directory, alias, 'dir');
    await assert.rejects(saveDocument(doc, 'my changes', path.join(alias, 'hello.py'), true), /changed on disk/);
    assert.equal(await fs.readFile(filename, 'utf8'), 'externally changed');
  }
});

test('preserves a leading BOM character and original permissions', async t => {
  const directory = await workspace(t);
  const filename = path.join(directory, 'mode.js');
  const bytes = Buffer.from([0xef, 0xbb, 0xbf, 0xef, 0xbb, 0xbf, 0x61]);
  await fs.writeFile(filename, bytes);
  await fs.chmod(filename, 0o777);
  const doc = await loadDocument(filename);
  assert.equal(doc.text, '\ufeffa');
  await saveDocument(doc, doc.text);
  assert.deepEqual(await fs.readFile(filename), bytes);
  if (process.platform !== 'win32') assert.equal((await fs.stat(filename)).mode & 0o777, 0o777);
});

test('Save As leaves the original alone and rejects unsupported extensions', async t => {
  const directory = await workspace(t);
  const source = path.join(directory, 'source.js');
  const target = path.join(directory, 'copy.mjs');
  await fs.writeFile(source, 'original');
  const doc = await loadDocument(source);
  await assert.rejects(saveDocument(doc, 'edited', target), /Save As/);
  const saved = await saveDocument(doc, 'edited', target, true);
  assert.equal(saved.name, 'copy.mjs');
  assert.equal(await fs.readFile(source, 'utf8'), 'original');
  assert.equal(await fs.readFile(target, 'utf8'), 'edited');
  await assert.rejects(saveDocument(saved, 'edited', path.join(directory, 'bad.pyc'), true), /supported text-file extension/);
});

test('binary, invalid UTF-8 and mixed line endings cannot be overwritten', async t => {
  const directory = await workspace(t);
  for (const [name, content] of [
    ['bytecode.pyc', Buffer.alloc(PREVIEW_BYTES + 1, 0xaa)],
    ['invalid.c', Buffer.from([0xff, 0xfe])],
    ['nul.js', Buffer.from([65, 0, 66])],
    ['mixed.h', Buffer.from('one\r\ntwo\n')]
  ]) {
    const filename = path.join(directory, name);
    await fs.writeFile(filename, content);
    const doc = await loadDocument(filename);
    assert.equal(doc.editable, false);
    if (name === 'bytecode.pyc') assert.equal(doc.previewTruncated, true);
    await assert.rejects(saveDocument(doc, 'overwrite'), /read-only/);
    assert.deepEqual(await fs.readFile(filename), content);
  }
});

test('rejects oversized text instead of partially opening or saving it', async t => {
  const directory = await workspace(t);
  const filename = path.join(directory, 'large.html');
  await fs.writeFile(filename, Buffer.alloc(MAX_TEXT_BYTES + 1, 0x61));
  await assert.rejects(loadDocument(filename), /8 MiB/);
  await fs.writeFile(filename, 'small');
  const doc = await loadDocument(filename);
  await assert.rejects(saveDocument(doc, 'a'.repeat(MAX_TEXT_BYTES + 1)), /8 MiB/);
  assert.equal(await fs.readFile(filename, 'utf8'), 'small');
});
