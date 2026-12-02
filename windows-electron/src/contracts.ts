export interface ProjectEntry {
  name: string;
  path: string;
  kind: "file" | "directory";
  children?: ProjectEntry[];
}

export interface ProjectState {
  root: string;
  entries: ProjectEntry[];
}

export interface OpenSourceResult extends ProjectState {
  relativePath: string;
  source: string;
}

export interface CreatedProjectItem extends ProjectState {
  createdPath: string;
}

export interface ProcessResult {
  exitCode: number;
  output: string;
}

export interface ProcessOutput {
  id: string;
  text: string;
}

export interface AIRequest {
  provider: "openai" | "ollama";
  model: string;
  prompt: string;
  apiKey: string;
}

export interface AIResult {
  source: string;
  valid: boolean;
  output: string;
}

export interface VektkoveAPI {
  version(): Promise<string>;
  openProject(): Promise<ProjectState | null>;
  openFile(): Promise<OpenSourceResult | null>;
  selectModel(): Promise<string | null>;
  currentProject(): Promise<ProjectState | null>;
  readSource(relativePath: string): Promise<OpenSourceResult>;
  saveSource(
    relativePath: string | null,
    source: string,
    saveAs: boolean
  ): Promise<OpenSourceResult>;
  createProjectItem(
    parent: string,
    name: string,
    folder: boolean
  ): Promise<CreatedProjectItem>;
  compileSource(
    source: string,
    relativePath: string | null
  ): Promise<ProcessResult | null>;
  openLauncher(source: string | null, relativePath: string | null, emulate: boolean): Promise<void>;
  runSource(
    source: string,
    relativePath: string | null,
    emulate: boolean,
    id: string
  ): Promise<ProcessResult>;
  stopProcess(id: string): Promise<void>;
  manual(): Promise<string>;
  generateCode(request: AIRequest): Promise<AIResult>;
  onProcessOutput(handler: (message: ProcessOutput) => void): () => void;
}

export interface LauncherState {
  fileName: string | null;
  hasSource: boolean;
  autoRun: boolean;
  emulate: boolean;
}

export interface LauncherAPI {
  state(): Promise<LauncherState>;
  openFile(): Promise<LauncherState | null>;
  run(id: string, emulate: boolean): Promise<ProcessResult>;
  stop(id: string): Promise<void>;
  onProcessOutput(handler: (message: ProcessOutput) => void): () => void;
}
