const fs = require("node:fs");
const path = require("node:path");

const runtimeVersion = process.env.VEKTKOVE_RUNTIME_VERSION || "2.1.1";

function verifyPE(file, machine, version) {
  const buffer = fs.readFileSync(file);
  if (buffer.length < 64 || buffer.toString("ascii", 0, 2) !== "MZ") {
    throw new Error(`${file} is not a Windows executable.`);
  }
  const peOffset = buffer.readUInt32LE(0x3c);
  if (peOffset + 6 > buffer.length ||
      buffer.toString("binary", peOffset, peOffset + 4) !== "PE\0\0" ||
      buffer.readUInt16LE(peOffset + 4) !== machine) {
    throw new Error(`${file} has the wrong Windows architecture.`);
  }
  if (version && !buffer.includes(Buffer.from(`Vektkove ${version}\0`))) {
    throw new Error(`${file} is not the expected Vektkove ${version} runner.`);
  }
}

function verifyELF(file, machine, version) {
  const buffer = fs.readFileSync(file);
  if (buffer.length < 20 || buffer.toString("binary", 0, 4) !== "\x7fELF" || buffer[4] !== 2 ||
      buffer.readUInt16LE(18) !== machine) {
    throw new Error(`${file} has the wrong Linux architecture.`);
  }
  if (version && !buffer.includes(Buffer.from(`Vektkove ${version}\0`))) {
    throw new Error(`${file} is not the expected Vektkove ${version} runner.`);
  }
}

if (require.main === module && process.argv[3] === "linux") {
  const source = process.argv[2];
  for (const [architecture, machine] of [["linux-x64", 0x3e], ["linux-aarch64", 0xb7]]) {
    const directory = path.join(source, architecture);
    verifyELF(path.join(directory, "vk"), machine, runtimeVersion);
    verifyELF(path.join(directory, "libSDL3.so"), machine);
    for (const name of ["python_runtime.py", "SDL3-LICENSE.txt"]) {
      fs.accessSync(path.join(directory, name), fs.constants.R_OK);
    }
  }
} else if (require.main === module) {
  const source = process.argv[2];
  if (!source) throw new Error("Provide the emulator runtime directory.");
  for (const [architecture, machine] of [["windows-x64", 0x8664], ["windows-arm64", 0xaa64]]) {
    const directory = path.join(source, architecture);
    verifyPE(path.join(directory, "vk.exe"), machine, runtimeVersion);
    verifyPE(path.join(directory, "SDL3.dll"), machine);
    for (const name of ["python_runtime.py", "SDL3-LICENSE.txt"]) {
      fs.accessSync(path.join(directory, name), fs.constants.R_OK);
    }
  }
}

module.exports = { verifyPE, verifyELF };
