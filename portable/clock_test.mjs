import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { mkdtempSync, rmdirSync, unlinkSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const runners = process.argv.slice(2);
assert.ok(runners.length, 'usage: clock_test.mjs runner [runner ...]');
const work = mkdtempSync(join(tmpdir(), 'vektkove-clock-'));
const source = join(work, 'clock.vk');
const bytecode = join(work, 'clock.vkb');
try {
  writeFileSync(source, 'text epoch "old"\ntime_now epoch\ndate_now date\nout $epoch\nout $date\n');
  const compiled = spawnSync(runners[0], ['compile', source, bytecode], { encoding: 'utf8', timeout: 15000 });
  assert.equal(compiled.status, 0, compiled.stderr);
  for (const runner of runners) {
    for (const program of [source, bytecode]) {
      const before = Date.now();
      const result = spawnSync(runner, ['run', program], { encoding: 'utf8', timeout: 15000 });
      const after = Date.now();
      assert.equal(result.status, 0, result.stderr);
      const lines = result.stdout.trim().split('\n');
      assert.equal(lines.length, 2, result.stdout);
      const epoch = Number(lines[0]) * 1000;
      assert.ok(Number.isFinite(epoch) && epoch >= before - 1000 && epoch <= after + 1000, lines[0]);
      assert.match(lines[1], /^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z$/);
      const date = Date.parse(lines[1]);
      assert.ok(Number.isFinite(date) && date >= before - 2000 && date <= after + 1000, lines[1]);
    }
    writeFileSync(source, 'time_now 4invalid\n');
    const invalid = spawnSync(runner, ['run', source], { encoding: 'utf8', timeout: 15000 });
    assert.notEqual(invalid.status, 0);
    assert.match(invalid.stderr, /Invalid variable name\./);
    writeFileSync(source, 'text epoch "old"\ntime_now epoch\ndate_now date\nout $epoch\nout $date\n');
  }
  console.log('Clock tests passed');
} finally {
  for (const file of [source, bytecode]) {
    try { unlinkSync(file); } catch (error) { if (error.code !== 'ENOENT') throw error; }
  }
  rmdirSync(work);
}
