import assert from "node:assert/strict";
import { mkdtempSync, mkdirSync, rmSync, writeFileSync } from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawnSync } from "node:child_process";

const temp = mkdtempSync(path.join(os.tmpdir(), "vektkove-modules-"));
const moduleDir = path.join(temp, "lib");
mkdirSync(moduleDir);
writeFileSync(path.join(temp, "main.vk"), [
  'import "lib/child.vk" # load shared module',
  'import "./lib/child.vk"',
  'out "root"',
].join("\n"));
writeFileSync(path.join(moduleDir, "child.vk"), [
  'import "nested.vk"',
  'out "child"',
].join("\n"));
writeFileSync(path.join(moduleDir, "nested.vk"), 'out "nested"\n');
writeFileSync(path.join(temp, "bad.vk"), 'import "lib/invalid.vk"\n');
writeFileSync(path.join(moduleDir, "invalid.vk"), "not_a_command\n");
writeFileSync(path.join(temp, "blocks.vk"), 'import "lib/blocks.vk"\nout (triple(3))\nout "root"\n');
writeFileSync(path.join(moduleDir, "blocks.vk"), 'function triple(value):\n    return (value * 3)\nif 1:\n    out "block"\nout "after"\n');
writeFileSync(path.join(temp, "bad-blocks.vk"), 'import "lib/bad-blocks.vk"\n');
writeFileSync(path.join(moduleDir, "bad-blocks.vk"), 'if 1:\n    out "block"\n    not_a_command\n');
writeFileSync(path.join(temp, "cycle-a.vk"), 'import "cycle-b.vk"\n');
writeFileSync(path.join(temp, "cycle-b.vk"), 'import "cycle-a.vk"\n');

try {
  for (const executable of process.argv.slice(2)) {
    const success = spawnSync(executable, ["run", path.join(temp, "main.vk")], { encoding: "utf8" });
    assert.equal(success.status, 0, `${executable}: ${success.stderr}`);
    assert.equal(success.stdout, "nested\nchild\nroot\n");

    const bad = spawnSync(executable, ["check", path.join(temp, "bad.vk")], { encoding: "utf8" });
    assert.notEqual(bad.status, 0, `${executable} accepted invalid imported source`);
    assert.match(bad.stderr, /invalid\.vk:1: Unknown command/);

    const blocks = spawnSync(executable, ["run", path.join(temp, "blocks.vk")], { encoding: "utf8" });
    assert.equal(blocks.status, 0, `${executable}: ${blocks.stderr}`);
    assert.equal(blocks.stdout, "block\nafter\n9\nroot\n");

    const badBlocks = spawnSync(executable, ["check", path.join(temp, "bad-blocks.vk")], { encoding: "utf8" });
    assert.notEqual(badBlocks.status, 0, `${executable} accepted invalid imported block`);
    assert.match(badBlocks.stderr, /bad-blocks\.vk:3: Unknown command/);

    const cycle = spawnSync(executable, ["check", path.join(temp, "cycle-a.vk")], { encoding: "utf8" });
    assert.notEqual(cycle.status, 0, `${executable} accepted an import cycle`);
    assert.match(cycle.stderr, /cycle-b\.vk:1: import cycle reaches/);
  }
} finally {
  rmSync(temp, { recursive: true, force: true });
}

console.log("Source module import tests passed");
