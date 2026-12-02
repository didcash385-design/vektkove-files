const fs = require("node:fs");
const path = require("node:path");

const releaseDirectory = path.resolve(__dirname, "..", "release");
const x64Archive = path.join(
  releaseDirectory,
  "vektkove-2.1.2-windows-x64-electron.zip"
);
const amd64Archive = path.join(
  releaseDirectory,
  "vektkove-2.1.2-windows-amd64-electron.zip"
);

if (!fs.existsSync(x64Archive)) {
  throw new Error(`Missing x64 package: ${x64Archive}`);
}
fs.copyFileSync(x64Archive, amd64Archive);
console.log(`Created AMD64 alias: ${amd64Archive}`);
