const assert = require("node:assert/strict");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const test = require("node:test");
const { verifyPE } = require("../scripts/verify-runtime.cjs");

test("runtime preflight rejects incorrect architecture and version", (t) => {
  const directory = fs.mkdtempSync(path.join(os.tmpdir(), "vektkove-pe-test-"));
  t.after(() => fs.rmSync(directory, { recursive: true, force: true }));
  const file = path.join(directory, "vk.exe");
  const executable = Buffer.alloc(160);
  executable.write("MZ", 0);
  executable.writeUInt32LE(64, 0x3c);
  executable.write("PE\0\0", 64);
  executable.writeUInt16LE(0x8664, 68);
  executable.write("Vektkove 2.1.1\0", 80);
  fs.writeFileSync(file, executable);

  assert.doesNotThrow(() => verifyPE(file, 0x8664, "2.1.1"));
  assert.throws(() => verifyPE(file, 0xaa64, "2.1.1"), /architecture/);
  assert.throws(() => verifyPE(file, 0x8664, "2.1.2"), /expected Vektkove 2.1.2/);
  fs.writeFileSync(file, "not a Windows executable");
  assert.throws(() => verifyPE(file, 0x8664), /not a Windows executable/);
});
