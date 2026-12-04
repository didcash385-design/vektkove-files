'use strict';

const { app, BrowserWindow, dialog } = require('electron');
const fs = require('node:fs/promises');
const os = require('node:os');
const path = require('node:path');
const assert = require('node:assert/strict');

async function waitFor(check) {
  for (let attempt = 0; attempt < 100; attempt++) {
    if (await check()) return;
    await new Promise(resolve => setTimeout(resolve, 50));
  }
  throw new Error('Timed out waiting for the editor.');
}

async function main() {
  const directory = await fs.mkdtemp(path.join(os.tmpdir(), 'file-studio-ui-'));
  const text = path.join(directory, 'example.py');
  const bytecode = path.join(directory, 'example.pyc');
  try {
    await fs.writeFile(text, 'print("hello")\n');
    await fs.writeFile(bytecode, Buffer.from([0, 1, 0xff]));
    let selected = text;
    dialog.showOpenDialog = async () => ({ canceled: false, filePaths: [selected] });
    require('../main.cjs');
    await app.whenReady();
    await waitFor(() => BrowserWindow.getAllWindows().length > 0);
    const win = BrowserWindow.getAllWindows()[0];
    if (win.webContents.isLoading()) await new Promise(resolve => win.webContents.once('did-finish-load', resolve));
    await win.webContents.executeJavaScript("document.getElementById('open-button').click()");
    await waitFor(async () => await win.webContents.executeJavaScript("document.getElementById('tab-name').textContent") === 'example.py');
    assert.equal(await win.webContents.executeJavaScript("document.getElementById('editor').value"), 'print("hello")\n');
    await win.webContents.executeJavaScript("const e = document.getElementById('editor'); e.value = 'edited\\n'; e.dispatchEvent(new Event('input')); document.getElementById('save-button').click();");
    await waitFor(async () => await fs.readFile(text, 'utf8') === 'edited\n');
    await waitFor(async () => await win.webContents.executeJavaScript("document.getElementById('status').textContent") === 'All changes saved');
    selected = bytecode;
    await win.webContents.executeJavaScript("window.confirm = () => false; document.getElementById('editor').value = 'unsaved'; document.getElementById('editor').dispatchEvent(new Event('input')); document.getElementById('open-button').click();");
    assert.equal(await win.webContents.executeJavaScript("document.getElementById('tab-name').textContent"), 'example.py');
    assert.equal(await win.webContents.executeJavaScript("document.getElementById('editor').value"), 'unsaved');
    await win.webContents.executeJavaScript("document.getElementById('editor').value = 'edited\\n'; document.getElementById('editor').dispatchEvent(new Event('input'));");
    await win.webContents.executeJavaScript("document.getElementById('open-button').click()");
    await waitFor(async () => await win.webContents.executeJavaScript("document.getElementById('tab-name').textContent") === 'example.pyc');
    assert.equal(await win.webContents.executeJavaScript("document.getElementById('editor').readOnly"), true);
    assert.match(await win.webContents.executeJavaScript("document.getElementById('editor').value"), /00 01 ff/);
    selected = path.join(directory, 'invalid.txt');
    await win.webContents.executeJavaScript("document.getElementById('open-button').click()");
    await waitFor(async () => await win.webContents.executeJavaScript("!document.getElementById('toast').hidden"));
    assert.match(await win.webContents.executeJavaScript("document.getElementById('toast').textContent"), /Unsupported file type/);
    assert.equal(await win.webContents.executeJavaScript("document.getElementById('tab-name').textContent"), 'example.pyc');
    selected = text;
    await win.webContents.executeJavaScript("document.getElementById('open-button').click()");
    await waitFor(async () => await win.webContents.executeJavaScript("document.getElementById('tab-name').textContent") === 'example.py');
    await win.webContents.executeJavaScript("document.getElementById('editor').value = 'unsaved'; document.getElementById('editor').dispatchEvent(new Event('input'));");
    let closePrompts = 0;
    dialog.showMessageBoxSync = () => { closePrompts++; return 0; };
    win.close();
    await waitFor(() => closePrompts > 0);
    assert.equal(win.isDestroyed(), false);
    assert.equal(await win.webContents.executeJavaScript("document.getElementById('editor').value"), 'unsaved');
    console.log('Offline editor UI smoke test passed.');
    win.destroy();
  } finally {
    await fs.unlink(text);
    await fs.unlink(bytecode);
    await fs.rmdir(directory);
  }
}

main().then(() => app.quit(), error => { console.error(error); app.exit(1); });
