const assert = require("node:assert/strict");
const path = require("node:path");
const { app, BrowserWindow } = require("electron");

app.setAppPath(path.resolve(__dirname, ".."));
app.setVersion(require("../package.json").version);
require("../dist/main.cjs");

async function waitFor(predicate, message) {
  const deadline = Date.now() + 20000;
  while (Date.now() < deadline) {
    const result = await predicate();
    if (result) return result;
    await new Promise((resolve) => setTimeout(resolve, 100));
  }
  throw new Error(message);
}

app.whenReady().then(async () => {
  try {
    const editor = await waitFor(
      () => BrowserWindow.getAllWindows()[0],
      "Editor window did not open."
    );
    await waitFor(
      () => editor.webContents.executeJavaScript("document.readyState === 'complete' && !!window.vektkove"),
      "Editor preload did not load."
    );
    const title = await editor.webContents.executeJavaScript("window.vektkove.version()");
    assert.equal(title, "2.1.2");
    await editor.webContents.executeJavaScript("document.getElementById('open-maker').click()");
    await waitFor(
      () => editor.webContents.executeJavaScript("document.getElementById('maker-dialog').open"),
      "UI Maker did not open."
    );
    await editor.webContents.executeJavaScript("document.getElementById('add-button').click()");
    await waitFor(
      () => editor.webContents.executeJavaScript("document.querySelectorAll('.designer-control').length === 1"),
      "UI Maker did not add a button."
    );
    const design = await editor.webContents.executeJavaScript(`({
      open: document.getElementById('maker-dialog').open,
      controls: document.querySelectorAll('.designer-control').length,
      source: document.getElementById('maker-source').textContent
    })`);
    assert.equal(design.open, true);
    assert.equal(design.controls, 1);
    assert.match(design.source, /ui_button "Button"/);
    await editor.webContents.executeJavaScript("document.getElementById('maker-close').click()");
    const source = (process.platform === "win32" || process.platform === "linux") ? 'out "launcher smoke"\nhalt\n' : null;
    await editor.webContents.executeJavaScript(
      `window.vektkove.openLauncher(${JSON.stringify(source)}, null, false)`
    );
    const launcher = await waitFor(
      () => BrowserWindow.getAllWindows().find((window) => window !== editor),
      "Launcher window did not open."
    );
    await waitFor(
      () => launcher.webContents.executeJavaScript("document.readyState === 'complete' && !!window.launcher"),
      "Launcher preload did not load."
    );
    if ((process.platform === "win32" || process.platform === "linux")) {
      const output = await waitFor(async () => {
        const content = await launcher.webContents.executeJavaScript(
          "({text: document.getElementById('launcher-output').textContent, status: document.getElementById('launcher-status').textContent})"
        );
        if (content.status.includes("exited") || content.status.includes("Error")) {
          throw new Error(`Launcher failed: ${content.status} ${content.text}`);
        }
        return content.status.includes("successfully") ? content.text : null;
      }, "Launcher did not finish its test program.");
      assert.match(output, /launcher smoke/);
    }
    console.log("Electron editor and launcher smoke test passed.");
    app.exit(0);
  } catch (error) {
    console.error(error);
    app.exit(1);
  }
}).catch((error) => {
  console.error(error);
  app.exit(1);
});
