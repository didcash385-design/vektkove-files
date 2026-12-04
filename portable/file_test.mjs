import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmdirSync, truncateSync, unlinkSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const runners = process.argv.slice(2);
assert.ok(runners.length, 'usage: file_test.mjs runner [runner ...]');
const work = mkdtempSync(join(tmpdir(), 'vektkove-file-'));
const source = join(work, 'program.vk');
const bytecode = join(work, 'program.vkb');
const data = join(work, 'text-é.txt');
const invalid = join(work, 'invalid.txt');
const missing = join(work, 'missing.txt');
const boundary = join(work, 'boundary.txt');
const quoted = value => JSON.stringify(value);

try {
  writeFileSync(invalid, Buffer.from([0x61, 0x00, 0xff]));
  writeFileSync(source, [
    `file_write ${quoted(data)} "Héllo\\n"`,
    `file_append ${quoted(data)} "world"`,
    `file_read result ${quoted(data)}`,
    'out $result',
    'try:',
    `    file_read result ${quoted(missing)}`,
    'catch error:',
    '    out $error',
    'try:',
    `    file_read result ${quoted(invalid)}`,
    'catch error:',
    '    out $error',
    'try:',
    `    file_write ${quoted(data)} 42`,
    'catch error:',
    '    out $error',
    'out $result',
  ].join('\n'));
  const expected = 'Héllo\nworld\nCould not open file for reading.\nFile must contain UTF-8 text without NUL bytes.\nFile path and contents must be text.\nHéllo\nworld\n';
  for (const runner of runners) {
    const compiled = spawnSync(runner, ['compile', source, bytecode], { encoding: 'utf8' });
    assert.equal(compiled.status, 0, `${runner}: ${compiled.stderr}`);
    for (const program of [source, bytecode]) {
      const result = spawnSync(runner, ['run', program], { encoding: 'utf8' });
      assert.equal(result.status, 0, `${runner}: ${result.stderr}`);
      assert.equal(result.stdout, expected);
      assert.equal(readFileSync(data, 'utf8'), 'Héllo\nworld');
    }
    const nulSource = join(work, 'nul.vk');
    writeFileSync(nulSource, `text contents "x\\u0000y"\nfile_write ${quoted(data)} $contents\n`);
    const nul = spawnSync(runner, ['run', nulSource], { encoding: 'utf8' });
    assert.notEqual(nul.status, 0);
    assert.match(nul.stderr, /Invalid quoted string\./);
    assert.equal(readFileSync(data, 'utf8'), 'Héllo\nworld');
  }
  writeFileSync(source, `file_read contents ${quoted(boundary)}\nout "ok"\n`);
  writeFileSync(boundary, Buffer.alloc(64 * 1024 * 1024, 0x61));
  for (const runner of runners) {
    const result = spawnSync(runner, ['run', source], { encoding: 'utf8' });
    assert.equal(result.status, 0, `${runner}: ${result.stderr}`);
    assert.equal(result.stdout, 'ok\n');
  }
  truncateSync(boundary, 64 * 1024 * 1024 + 1);
  for (const runner of runners) {
    const result = spawnSync(runner, ['run', source], { encoding: 'utf8' });
    assert.notEqual(result.status, 0);
    assert.match(result.stderr, /File exceeds the 64 MiB limit/);
  }
  console.log('Text file tests passed');
} finally {
  for (const file of [source, bytecode, data, invalid, boundary, join(work, 'nul.vk')]) {
    try { unlinkSync(file); } catch (error) { if (error.code !== 'ENOENT') throw error; }
  }
  rmdirSync(work);
}
