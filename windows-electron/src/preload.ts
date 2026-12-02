import { contextBridge, ipcRenderer, type IpcRendererEvent } from "electron";
import type {
  AIRequest,
  AIResult,
  CreatedProjectItem,
  OpenSourceResult,
  ProcessOutput,
  ProcessResult,
  ProjectState,
  VektkoveAPI
} from "./contracts";

const api: VektkoveAPI = {
  version: () => ipcRenderer.invoke("app:version"),
  openProject: () => ipcRenderer.invoke("project:open"),
  openFile: () => ipcRenderer.invoke("source:open"),
  selectModel: () => ipcRenderer.invoke("model:select"),
  currentProject: () => ipcRenderer.invoke("project:current"),
  readSource: (relativePath: string): Promise<OpenSourceResult> =>
    ipcRenderer.invoke("source:read", relativePath),
  saveSource: (
    relativePath: string | null,
    source: string,
    saveAs: boolean
  ): Promise<OpenSourceResult> =>
    ipcRenderer.invoke("source:save", relativePath, source, saveAs),
  createProjectItem: (
    parent: string,
    name: string,
    folder: boolean
  ): Promise<CreatedProjectItem> =>
    ipcRenderer.invoke("project:create", parent, name, folder),
  compileSource: (
    source: string,
    relativePath: string | null
  ): Promise<ProcessResult | null> =>
    ipcRenderer.invoke("program:compile", source, relativePath),
  openLauncher: (source: string | null, relativePath: string | null, emulate: boolean): Promise<void> =>
    ipcRenderer.invoke("launcher:open", source, relativePath, emulate),
  runSource: (
    source: string,
    relativePath: string | null,
    emulate: boolean,
    id: string
  ): Promise<ProcessResult> =>
    ipcRenderer.invoke("program:run", source, relativePath, emulate, id),
  stopProcess: (id: string): Promise<void> =>
    ipcRenderer.invoke("program:stop", id),
  manual: () => ipcRenderer.invoke("manual:read"),
  generateCode: (request: AIRequest): Promise<AIResult> =>
    ipcRenderer.invoke("ai:generate", request),
  onProcessOutput: (handler: (message: ProcessOutput) => void): (() => void) => {
    const listener = (_event: IpcRendererEvent, message: ProcessOutput): void => {
      handler(message);
    };
    ipcRenderer.on("program:output", listener);
    return () => ipcRenderer.removeListener("program:output", listener);
  }
};

contextBridge.exposeInMainWorld("vektkove", api);
