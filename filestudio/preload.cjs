'use strict';

const { contextBridge, ipcRenderer, webUtils } = require('electron');

contextBridge.exposeInMainWorld('studio', {
  open: () => ipcRenderer.invoke('studio:open'),
  drop: file => ipcRenderer.invoke('studio:drop', webUtils.getPathForFile(file)),
  save: (text, saveAs) => ipcRenderer.invoke('studio:save', text, saveAs)
});
