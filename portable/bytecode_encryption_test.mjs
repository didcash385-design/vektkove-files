import { mkdtemp, readFile, rm, stat, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { spawnSync } from 'node:child_process';
import { strict as assert } from 'node:assert';

const primary = process.argv[2];
const secondary = process.argv[3] ?? primary;
if (!primary) throw new Error('Expected the primary Vektkove CLI path');

const directory = await mkdtemp(join(tmpdir(), 'vektkove-bytecode-'));
const source = join(directory, 'secret.vk');
const key = join(directory, 'secret.key');
const wrongKey = join(directory, 'wrong.key');
const encrypted = join(directory, 'secret.vebr');
const portableEncrypted = join(directory, 'portable-secret.vebr');
const plain = join(directory, 'plain.vkb');
const secret = 'VEKTKOVE_ENCRYPTED_BYTECODE_SECRET';

function run(binary, args) {
  const result = spawnSync(resolve(binary), args, { encoding: 'utf8', windowsHide: true });
  if (result.error) throw result.error;
  return result;
}

function runOk(binary, args) {
  const result = run(binary, args);
  assert.equal(result.status, 0, `${binary} ${args.join(' ')} failed: ${result.stderr}`);
  return result;
}

function normalizeNewlines(value) {
  return value.replace(/\r\n/g, '\n');
}

try {
  await writeFile(source, `text message "${secret}"\nout $message\nhalt\n`);
  runOk(primary, ['keygen', key]);
  const keyBytes = await readFile(key);
  assert.equal(keyBytes.length, 32);
  if (process.platform !== 'win32') {
    const { mode } = await stat(key);
    assert.equal(mode & 0o777, 0o600);
  }
  assert.notEqual(run(secondary, ['keygen', key]).status, 0, 'keygen must not overwrite an existing key');
  assert.deepEqual(await readFile(key), keyBytes);

  assert.notEqual(run(primary, ['compile', source, encrypted]).status, 0, '.vebr compilation must require a key');
  assert.notEqual(run(primary, ['compile', source, plain, '--key-file', key]).status, 0, '--key-file must not encrypt .vkb output');
  runOk(primary, ['compile', source, plain]);
  runOk(primary, ['run', plain]);

  runOk(primary, ['compile', source, encrypted, '--key-file', key]);
  const ciphertext = await readFile(encrypted);
  assert.equal(ciphertext.subarray(0, 8).toString('binary'), 'VKEBR01\0');
  assert.equal(ciphertext.includes(Buffer.from(secret)), false, 'encrypted bytecode must not expose source strings');
  assert.equal(run(primary, ['run', encrypted]).status, 1, 'running .vebr must require a key');
  assert.equal(normalizeNewlines(runOk(primary, ['run', encrypted, '--key-file', key]).stdout), `${secret}\n`);
  assert.equal(normalizeNewlines(runOk(secondary, ['run', encrypted, '--key-file', key]).stdout), `${secret}\n`);
  runOk(secondary, ['compile', source, portableEncrypted, '--key-file', key]);
  assert.equal(normalizeNewlines(runOk(primary, ['run', portableEncrypted, '--key-file', key]).stdout), `${secret}\n`);

  runOk(secondary, ['keygen', wrongKey]);
  const wrongResult = run(primary, ['run', encrypted, '--key-file', wrongKey]);
  assert.equal(wrongResult.status, 1, 'incorrect key must be rejected');
  assert.equal(wrongResult.stdout, '');
  assert.match(wrongResult.stderr, /authenticate/);

  const alteredBytes = Buffer.from(ciphertext);
  alteredBytes[alteredBytes.length - 1] ^= 1;
  const altered = join(directory, 'altered.vebr');
  await writeFile(altered, alteredBytes);
  assert.equal(run(primary, ['run', altered, '--key-file', key]).status, 1, 'modified ciphertext must be rejected');

  const truncated = join(directory, 'truncated.vebr');
  await writeFile(truncated, ciphertext.subarray(0, 20));
  assert.equal(run(secondary, ['run', truncated, '--key-file', key]).status, 1, 'truncated ciphertext must be rejected');

  const shortKey = join(directory, 'short.key');
  const longKey = join(directory, 'long.key');
  await writeFile(shortKey, Buffer.alloc(31));
  await writeFile(longKey, Buffer.alloc(33));
  assert.equal(run(primary, ['run', encrypted, '--key-file', shortKey]).status, 1, 'short keys must be rejected');
  assert.equal(run(secondary, ['run', encrypted, '--key-file', longKey]).status, 1, 'long keys must be rejected');

  console.log('Encrypted bytecode tests passed');
} finally {
  await rm(directory, { recursive: true, force: true });
}
