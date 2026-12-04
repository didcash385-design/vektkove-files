const assert = require("node:assert/strict");
const { spawnSync } = require("node:child_process");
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

test("runtime preflight accepts the runner version selected by the build", (t) => {
  const directory = fs.mkdtempSync(path.join(os.tmpdir(), "vektkove-linux-test-"));
  t.after(() => fs.rmSync(directory, { recursive: true, force: true }));

  const writeELF = (file, machine, version) => {
    const executable = Buffer.alloc(96);
    executable.write("\x7fELF", 0);
    executable[4] = 2;
    executable.writeUInt16LE(machine, 18);
    if (version) executable.write(`Vektkove ${version}\0`, 32);
    fs.writeFileSync(file, executable);
  };
  for (const [architecture, machine] of [
    ["linux-x64", 0x3e],
    ["linux-aarch64", 0xb7],
  ]) {
    const runtime = path.join(directory, architecture);
    fs.mkdirSync(runtime);
    writeELF(path.join(runtime, "vk"), machine, "2.3.0");
    writeELF(path.join(runtime, "libSDL3.so"), machine);
    fs.writeFileSync(path.join(runtime, "python_runtime.py"), "");
    fs.writeFileSync(path.join(runtime, "SDL3-LICENSE.txt"), "");
  }

  const result = spawnSync(
    process.execPath,
    [path.join(__dirname, "../scripts/verify-runtime.cjs"), directory, "linux"],
    {
      encoding: "utf8",
      env: { ...process.env, VEKTKOVE_RUNTIME_VERSION: "2.3.0" },
    },
  );
  assert.equal(result.status, 0, result.stderr);
});
