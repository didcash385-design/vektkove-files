'use strict';

const { app, BrowserWindow, dialog, ipcMain, session } = require('electron');
const path = require('node:path');
const { pathToFileURL } = require('node:url');
const { loadDocument, saveDocument } = require('./document.cjs');

const page = pathToFileURL(path.join(__dirname, 'index.html')).href;
const filters = [{ name: 'Supported files', extensions: ['py', 'html', 'pyc', 'js', 'c', 'mjs', 'm', 'h'] }];
let window;
let document;

function publicDocument(value) {
  const { name, path: filePath, extension, size, editable, text, reason, previewTruncated, lineEnding, bom } = value;
  return { name, path: filePath, extension, size, editable, text, reason, previewTruncated, lineEnding, bom };
}

function trusted(event) {
  if (!window || event.sender !== window.webContents ||
      event.senderFrame !== window.webContents.mainFrame || event.senderFrame.url !== page) {
    throw new Error('Untrusted request.');
  }
}

async function openFile(filename) {
  const loaded = await loadDocument(filename);
  document = loaded;
  return publicDocument(loaded);
}

function createWindow() {
  window = new BrowserWindow({
    width: 1440, height: 900, minWidth: 760, minHeight: 560,
    backgroundColor: '#0a0c17',
    title: 'Vektkove File Studio',
    webPreferences: {
      preload: path.join(__dirname, 'preload.cjs'),
      nodeIntegration: false,
      contextIsolation: true,
      sandbox: true
    }
  });
  window.setMenuBarVisibility(false);
  window.webContents.setWindowOpenHandler(() => ({ action: 'deny' }));
  window.webContents.on('will-navigate', event => event.preventDefault());
  window.webContents.on('will-prevent-unload', event => {
    const choice = dialog.showMessageBoxSync(window, {
      type: 'warning',
      message: 'Discard unsaved changes?',
      detail: 'Your edits have not been saved.',
      buttons: ['Keep editing', 'Discard'], defaultId: 0, cancelId: 0, noLink: true
    });
    if (choice === 1) event.preventDefault();
  });
  window.on('closed', () => { window = null; document = null; });
  window.loadFile(path.join(__dirname, 'index.html')).catch(error => {
    console.error('Failed to load File Studio:', error);
    dialog.showErrorBox('File Studio could not start', error.message);
    app.quit();
  });
}

ipcMain.handle('studio:open', async event => {
  trusted(event);
  const result = await dialog.showOpenDialog(window, { properties: ['openFile'], filters });
  return result.canceled ? null : openFile(result.filePaths[0]);
});

ipcMain.handle('studio:drop', async (event, filename) => {
  trusted(event);
  if (typeof filename !== 'string' || !filename) throw new Error('Could not read the dropped file path.');
  return openFile(filename);
});

ipcMain.handle('studio:save', async (event, text, saveAs) => {
  trusted(event);
  if (!document) throw new Error('Open a file before saving.');
  if (typeof text !== 'string' || typeof saveAs !== 'boolean') throw new Error('Invalid save request.');
  let destination = document.path;
  if (saveAs) {
    const result = await dialog.showSaveDialog(window, {
      defaultPath: document.path,
      properties: process.platform === 'linux' ? ['showOverwriteConfirmation'] : [],
      filters: [{ name: 'Source files', extensions: ['py', 'html', 'js', 'c', 'mjs', 'm', 'h'] }]
    });
    if (result.canceled || !result.filePath) return null;
    destination = path.resolve(result.filePath);
  }
  document = await saveDocument(document, text, destination, saveAs);
  return publicDocument(document);
});

app.whenReady().then(() => {
  session.defaultSession.setPermissionRequestHandler((_contents, _permission, callback) => callback(false));
  session.defaultSession.webRequest.onBeforeRequest((details, callback) => {
    callback({ cancel: !details.url.startsWith('file:') && !details.url.startsWith('devtools:') });
  });
  createWindow();
  app.on('activate', () => { if (!window) createWindow(); });
});
app.on('window-all-closed', () => { if (process.platform !== 'darwin') app.quit(); });
