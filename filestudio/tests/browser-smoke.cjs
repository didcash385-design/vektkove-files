'use strict';

const { app, BrowserWindow, session } = require('electron');
const path = require('node:path');
const assert = require('node:assert/strict');

async function waitFor(check) {
  for (let attempt = 0; attempt < 100; attempt++) {
    if (await check()) return;
    await new Promise(resolve => setTimeout(resolve, 50));
  }
  throw new Error('Timed out waiting for the browser editor.');
}

async function main() {
  await app.whenReady();
  const win = new BrowserWindow({ show: false, webPreferences: { nodeIntegration: false, contextIsolation: true, sandbox: true } });
  try {
    await win.loadFile(path.join(__dirname, '../index.html'));
    await win.webContents.executeJavaScript(`
      const transfer = new DataTransfer();
      transfer.items.add(new File([new Uint8Array([0xef,0xbb,0xbf,97,13,10])], 'sample.py'));
      const picker = document.getElementById('browser-file-picker');
      picker.files = transfer.files;
      picker.dispatchEvent(new Event('change'));
    `);
    await waitFor(async () => await win.webContents.executeJavaScript("document.getElementById('tab-name').textContent") === 'sample.py');
    assert.equal(await win.webContents.executeJavaScript("document.getElementById('editor').value"), 'a\n');
    await win.webContents.executeJavaScript(`
      const create = URL.createObjectURL.bind(URL);
      URL.createObjectURL = blob => { window.testBytes = blob.arrayBuffer(); return create(blob); };
      document.getElementById('editor').value = 'b\\n';
      document.getElementById('editor').dispatchEvent(new Event('input'));
    `);
    const downloaded = new Promise(resolve => {
      session.defaultSession.once('will-download', (event, item) => {
        event.preventDefault();
        resolve(item.getFilename());
      });
    });
    await win.webContents.executeJavaScript("document.getElementById('save-button').click()");
    const name = await Promise.race([downloaded, new Promise((_, reject) => setTimeout(() => reject(new Error('Download was not requested.')), 5000))]);
    assert.equal(name, 'sample.py');
    const bytes = await win.webContents.executeJavaScript('window.testBytes.then(buffer => Array.from(new Uint8Array(buffer)))');
    assert.deepEqual(bytes, [0xef, 0xbb, 0xbf, 98, 13, 10]);
    assert.equal(await win.webContents.executeJavaScript("document.getElementById('dirty-dot').hidden"), false);
    await win.webContents.executeJavaScript(`
      window.confirm = () => true;
      const binary = new DataTransfer();
      binary.items.add(new File([new Uint8Array([0,1,255])], 'sample.pyc'));
      document.getElementById('browser-file-picker').files = binary.files;
      document.getElementById('browser-file-picker').dispatchEvent(new Event('change'));
    `);
    await waitFor(async () => await win.webContents.executeJavaScript("document.getElementById('tab-name').textContent") === 'sample.pyc');
    assert.equal(await win.webContents.executeJavaScript("document.getElementById('editor').readOnly"), true);
    assert.match(await win.webContents.executeJavaScript("document.getElementById('editor').value"), /00 01 ff/);
    console.log('Browser-mode smoke test passed.');
  } finally {
    win.destroy();
  }
}

main().then(() => app.quit(), error => { console.error(error); app.exit(1); });
