import { contextBridge, ipcRenderer, type IpcRendererEvent } from "electron";
import type { LauncherAPI, ProcessOutput } from "./contracts";

const api: LauncherAPI = {
  state: () => ipcRenderer.invoke("launcher:state"),
  openFile: () => ipcRenderer.invoke("launcher:select"),
  run: (id, emulate) => ipcRenderer.invoke("launcher:run", id, emulate),
  stop: (id) => ipcRenderer.invoke("launcher:stop", id),
  onProcessOutput: (handler) => {
    const listener = (_event: IpcRendererEvent, message: ProcessOutput): void => handler(message);
    ipcRenderer.on("program:output", listener);
    return () => ipcRenderer.removeListener("program:output", listener);
  }
};

contextBridge.exposeInMainWorld("launcher", api);
