import {
  app,
  BrowserWindow,
  dialog,
  ipcMain,
  Menu
} from "electron";
import { spawn, type ChildProcess } from "node:child_process";
import { promises as fs } from "node:fs";
import os from "node:os";
import path from "node:path";
import { randomUUID } from "node:crypto";
import type {
  AIRequest,
  AIResult,
  CreatedProjectItem,
  LauncherState,
  OpenSourceResult,
  ProcessResult,
  ProjectEntry,
  ProjectState
} from "./contracts";

const MAX_SOURCE_BYTES = 2 * 1024 * 1024;
const MAX_PROJECT_ENTRIES = 10_000;
const IGNORED_PROJECT_NAMES = new Set([
  ".git",
  "node_modules",
  ".venv",
  "venv",
  "dist",
  "build",
  "release"
]);

let mainWindow: BrowserWindow | null = null;
let projectRoot: string | null = null;
const runningProcesses = new Map<string, ChildProcess>();
interface LauncherSession {
  window: BrowserWindow;
  source: string | null;
  directory: string;
  fileName: string | null;
  autoRun: boolean;
  emulate: boolean;
  activeId: string | null;
  stopRequested: boolean;
}
const launcherSessions = new Map<number, LauncherSession>();

function assertTrustedSender(sender: Electron.WebContents): void {
  if (!mainWindow || sender !== mainWindow.webContents) {
    throw new Error("This request did not come from the Vektkove window.");
  }
}

function register(
  channel: string,
  handler: (...args: unknown[]) => unknown | Promise<unknown>
): void {
  ipcMain.handle(channel, async (event, ...args: unknown[]) => {
    assertTrustedSender(event.sender);
    return handler(...args);
  });
}

function stringArgument(value: unknown, name: string, maxLength: number): string {
  if (typeof value !== "string" || value.length > maxLength) {
    throw new Error(`${name} must be text no longer than ${maxLength} characters.`);
  }
  return value;
}

function optionalPathArgument(value: unknown): string | null {
  if (value === null) return null;
  return stringArgument(value, "Source path", 4096);
}

function rootPath(): string {
  if (!projectRoot) throw new Error("Open a project folder first.");
  return projectRoot;
}

function isWithin(parent: string, candidate: string): boolean {
  const relative = path.relative(parent, candidate);
  return relative !== "" && relative !== ".." &&
    !relative.startsWith(`..${path.sep}`) && !path.isAbsolute(relative);
}

function safeRelativePath(value: string): string {
  if (!value || path.isAbsolute(value)) {
    throw new Error("A project-relative file path is required.");
  }
  const normalized = path.normalize(value);
  if (
    normalized === "." ||
    normalized === ".." ||
    normalized.startsWith(`..${path.sep}`)
  ) {
    throw new Error("The requested path is outside the project folder.");
  }
  return normalized;
}

async function setProjectRoot(candidate: string): Promise<ProjectState> {
  const realRoot = await fs.realpath(candidate);
  const details = await fs.stat(realRoot);
  if (!details.isDirectory()) throw new Error("The selected project is not a folder.");
  projectRoot = realRoot;
  return { root: realRoot, entries: await listProjectEntries() };
}

async function listProjectEntries(): Promise<ProjectEntry[]> {
  const root = rootPath();
  let total = 0;

  async function visit(relativeDirectory: string, depth: number): Promise<ProjectEntry[]> {
    if (depth > 12) throw new Error("The project folder is nested too deeply to display.");
    const absoluteDirectory = relativeDirectory
      ? path.join(root, relativeDirectory)
      : root;
    const entries = await fs.readdir(absoluteDirectory, { withFileTypes: true });
    entries.sort((first, second) => {
      if (first.isDirectory() !== second.isDirectory()) {
        return first.isDirectory() ? -1 : 1;
      }
      return first.name.localeCompare(second.name, undefined, {
        numeric: true,
        sensitivity: "base"
      });
    });

    const result: ProjectEntry[] = [];
    for (const entry of entries) {
      if (
        entry.name.startsWith(".") ||
        IGNORED_PROJECT_NAMES.has(entry.name) ||
        entry.isSymbolicLink()
      ) {
        continue;
      }
      total++;
      if (total > MAX_PROJECT_ENTRIES) {
        throw new Error(`The project contains more than ${MAX_PROJECT_ENTRIES} visible entries.`);
      }
      const relativePath = relativeDirectory
        ? path.join(relativeDirectory, entry.name)
        : entry.name;
      if (entry.isDirectory()) {
        result.push({
          name: entry.name,
          path: relativePath,
          kind: "directory",
          children: await visit(relativePath, depth + 1)
        });
      } else if (entry.isFile()) {
        result.push({ name: entry.name, path: relativePath, kind: "file" });
      }
    }
    return result;
  }

  return visit("", 0);
}

async function currentProject(): Promise<ProjectState | null> {
  if (!projectRoot) return null;
  return { root: projectRoot, entries: await listProjectEntries() };
}

async function resolveProjectFile(relativePath: string): Promise<string> {
  const root = rootPath();
  const safePath = safeRelativePath(relativePath);
  const candidate = path.resolve(root, safePath);
  if (!isWithin(root, candidate)) {
    throw new Error("The requested file is outside the project folder.");
  }
  const details = await fs.lstat(candidate);
  if (!details.isFile() || details.isSymbolicLink()) {
    throw new Error("The selected project item is not a regular file.");
  }
  const realFile = await fs.realpath(candidate);
  if (!isWithin(root, realFile)) {
    throw new Error("The requested file resolves outside the project folder.");
  }
  return realFile;
}

async function resolveProjectDirectory(relativePath: string): Promise<string> {
  const root = rootPath();
  if (!relativePath) return root;
  const safePath = safeRelativePath(relativePath);
  const candidate = path.resolve(root, safePath);
  if (!isWithin(root, candidate)) {
    throw new Error("The requested folder is outside the project folder.");
  }
  const realDirectory = await fs.realpath(candidate);
  const details = await fs.stat(realDirectory);
  if (!details.isDirectory() || !isWithin(root, realDirectory)) {
    throw new Error("The selected project item is not a project folder.");
  }
  return realDirectory;
}

async function readProjectSource(relativePath: string): Promise<OpenSourceResult> {
  const fullPath = await resolveProjectFile(relativePath);
  const details = await fs.stat(fullPath);
  if (details.size > MAX_SOURCE_BYTES) {
    throw new Error("The selected file is larger than the 2 MB editor limit.");
  }
  const source = await fs.readFile(fullPath, "utf8");
  const root = rootPath();
  return {
    root,
    entries: await listProjectEntries(),
    relativePath: path.relative(root, fullPath),
    source
  };
}

function validateProjectItemName(name: string): string {
  const trimmed = name.trim();
  if (
    !trimmed ||
    trimmed.length > 120 ||
    trimmed === "." ||
    trimmed === ".." ||
    /[<>:"/\\|?*\u0000-\u001f]/.test(trimmed) ||
    /[. ]$/.test(trimmed) ||
    /^(con|prn|aux|nul|com[1-9]|lpt[1-9])(?:\..*)?$/i.test(trimmed)
  ) {
    throw new Error("Enter a valid Windows file or folder name.");
  }
  return trimmed;
}

async function createProjectItem(
  parentRelative: string,
  rawName: string,
  folder: boolean
): Promise<CreatedProjectItem> {
  const parent = await resolveProjectDirectory(parentRelative);
  let name = validateProjectItemName(rawName);
  if (!folder && !path.extname(name)) name += ".vk";
  const target = path.join(parent, name);
  if (!isWithin(rootPath(), target)) {
    throw new Error("The new item would be outside the project folder.");
  }
  if (folder) {
    await fs.mkdir(target);
  } else {
    const handle = await fs.open(target, "wx");
    await handle.close();
  }
  const project = await currentProject();
  if (!project) throw new Error("The project folder is no longer available.");
  return {
    ...project,
    createdPath: path.relative(rootPath(), target)
  };
}

function runtimeExecutable(): string {
  const platform =
    process.platform === "win32" ? "windows" :
    process.platform === "linux" ? "linux" : null;
  if (!platform) throw new Error("The bundled Vektkove runner is available only in the Windows and Linux apps.");
  const architecture =
    process.arch === "arm64" ? `${platform}-arm64` :
    process.arch === "x64" ? `${platform}-x64` : null;
  if (!architecture) throw new Error(`Unsupported architecture: ${process.arch}.`);
  const base = app.isPackaged
    ? process.resourcesPath
    : app.getAppPath();
  return path.join(base, "runtime", architecture, platform === "windows" ? "vk.exe" : "vk");
}

async function temporarySource(
  source: string,
  relativePath: string | null
): Promise<{ file: string; directory: string }> {
  const directory = relativePath
    ? path.dirname(await resolveProjectFile(relativePath))
    : projectRoot ?? os.tmpdir();
  const file = path.join(directory, `.vektkove-${randomUUID()}.vk`);
  await fs.writeFile(file, source, { encoding: "utf8", flag: "wx" });
  return { file, directory };
}

function runExecutable(
  args: string[],
  cwd: string,
  requestId?: string,
  outputTarget?: Electron.WebContents
): Promise<ProcessResult> {
  const executable = runtimeExecutable();
  return new Promise((resolve, reject) => {
    const child = spawn(executable, args, {
      cwd,
      windowsHide: true,
      stdio: ["ignore", "pipe", "pipe"]
    });
    if (requestId) runningProcesses.set(requestId, child);
    let output = "";
    const appendOutput = (chunk: Buffer): void => {
      const text = chunk.toString("utf8");
      if (output.length < 2_000_000) output += text;
      const target = outputTarget ?? mainWindow?.webContents;
      if (requestId && target && !target.isDestroyed()) {
        target.send("program:output", { id: requestId, text });
      }
    };
    child.stdout?.on("data", appendOutput);
    child.stderr?.on("data", appendOutput);
    child.once("error", (error) => {
      if (requestId) runningProcesses.delete(requestId);
      reject(error);
    });
    child.once("close", (code) => {
      if (requestId) runningProcesses.delete(requestId);
      resolve({
        exitCode: code ?? -1,
        output: output.length >= 2_000_000
          ? `${output}\n[Output truncated at 2 MB.]`
          : output
      });
    });
  });
}

function launcherState(session: LauncherSession): LauncherState {
  return {
    fileName: session.fileName,
    hasSource: session.source !== null,
    autoRun: session.autoRun,
    emulate: session.emulate
  };
}

function launcherSession(sender: Electron.WebContents): LauncherSession {
  const session = launcherSessions.get(sender.id);
  if (!session || session.window.webContents !== sender) {
    throw new Error("This request did not come from a Vektkove launcher.");
  }
  return session;
}

function registerLauncherHandlers(): void {
  ipcMain.handle("launcher:state", (event) => {
    const session = launcherSession(event.sender);
    const state = launcherState(session);
    session.autoRun = false;
    return state;
  });
  ipcMain.handle("launcher:select", async (event) => {
    const session = launcherSession(event.sender);
    if (session.activeId) throw new Error("Stop the running program before opening a file.");
    const result = await dialog.showOpenDialog(session.window, {
      properties: ["openFile"],
      filters: [{ name: "Vektkove source", extensions: ["vk"] }]
    });
    if (result.canceled || !result.filePaths[0]) return null;
    const selected = result.filePaths[0];
    const details = await fs.stat(selected);
    if (!details.isFile() || details.size > MAX_SOURCE_BYTES) {
      throw new Error("Choose a regular source file no larger than 2 MB.");
    }
    session.source = await fs.readFile(selected, "utf8");
    session.directory = path.dirname(selected);
    session.fileName = path.basename(selected);
    session.autoRun = false;
    return launcherState(session);
  });
  ipcMain.handle("launcher:run", async (event, rawId: unknown, rawEmulate: unknown) => {
    const session = launcherSession(event.sender);
    if (session.activeId) throw new Error("A program is already running.");
    if (session.source === null) throw new Error("Open a .vk file before testing.");
    const id = stringArgument(rawId, "Run ID", 80);
    if (!/^[\da-f-]{36}$/i.test(id) || runningProcesses.has(id)) throw new Error("Run ID is invalid.");
    if (typeof rawEmulate !== "boolean") throw new Error("Emulator setting is invalid.");
    session.activeId = id;
    session.stopRequested = false;
    const file = path.join(session.directory, `.vektkove-${randomUUID()}.vk`);
    let written = false;
    try {
      await fs.writeFile(file, session.source, { encoding: "utf8", flag: "wx" });
      written = true;
      if (session.stopRequested || session.window.isDestroyed()) throw new Error("Program was stopped before launch.");
      return await runExecutable(["run", file, ...(rawEmulate ? ["--emulate"] : [])], session.directory, id, event.sender);
    } finally {
      session.activeId = null;
      if (written) await fs.rm(file, { force: true });
    }
  });
  ipcMain.handle("launcher:stop", (event, rawId: unknown) => {
    const session = launcherSession(event.sender);
    const id = stringArgument(rawId, "Run ID", 80);
    if (id !== session.activeId) throw new Error("This launcher does not own that program.");
    session.stopRequested = true;
    const child = runningProcesses.get(id);
    if (child && !child.killed) child.kill();
  });
}

function openLauncher(source: string | null, directory: string, fileName: string | null, emulate: boolean): LauncherSession {
  const window = new BrowserWindow({
    width: 720,
    height: 480,
    minWidth: 520,
    minHeight: 340,
    title: "Vektkove Launcher",
    backgroundColor: "#111827",
    webPreferences: {
      preload: path.join(__dirname, "launcher-preload.cjs"),
      contextIsolation: true,
      nodeIntegration: false,
      sandbox: true
    }
  });
  const session: LauncherSession = {
    window, source, directory, fileName, autoRun: source !== null, emulate, activeId: null, stopRequested: false
  };
  launcherSessions.set(window.webContents.id, session);
  const senderId = window.webContents.id;
  window.on("closed", () => {
    if (session.activeId) {
      const child = runningProcesses.get(session.activeId);
      if (child && !child.killed) child.kill();
    }
    launcherSessions.delete(senderId);
  });
  void window.loadFile(path.join(app.getAppPath(), "launcher.html"));
  return session;
}

async function openLauncherForFile(candidate: string): Promise<void> {
  const file = path.resolve(candidate);
  const details = await fs.stat(file);
  if (!details.isFile() || details.size > MAX_SOURCE_BYTES) {
    throw new Error("Choose a regular source file no larger than 2 MB.");
  }
  const session = openLauncher(await fs.readFile(file, "utf8"), path.dirname(file), path.basename(file), true);
  session.autoRun = true;
}

function requestedSourceFile(): string | null {
  const args = process.argv.slice(app.isPackaged ? 1 : 2);
  return args.find((arg) => !arg.startsWith("-") && arg.toLowerCase().endsWith(".vk")) ?? null;
}

async function withTemporarySource<T>(
  source: string,
  relativePath: string | null,
  action: (file: string, directory: string) => Promise<T>
): Promise<T> {
  const temp = await temporarySource(source, relativePath);
  try {
    return await action(temp.file, temp.directory);
  } finally {
    await fs.rm(temp.file, { force: true });
  }
}

async function generateAI(request: AIRequest): Promise<AIResult> {
  const provider = request.provider;
  if (provider !== "openai" && provider !== "ollama") {
    throw new Error("Choose OpenAI or Ollama as the code-generation provider.");
  }
  const model = stringArgument(request.model, "Model", 120).trim();
  const prompt = stringArgument(request.prompt, "Request", 4000).trim();
  const apiKey = stringArgument(request.apiKey, "API key", 1000).trim();
  if (!model || !prompt) throw new Error("Enter a model and a code-generation request.");
  if (provider === "openai" && !apiKey) {
    throw new Error("An OpenAI API key is required.");
  }

  const systemPrompt =
    "Write one complete Vektkove program. Return only Vektkove source code, " +
    "one instruction per line, without Markdown fences. Use documented Vektkove " +
    "instructions and quote text with JSON escapes. Add halt when appropriate.";
  const endpoint = provider === "openai"
    ? "https://api.openai.com/v1/chat/completions"
    : "http://127.0.0.1:11434/api/chat";
  const headers: Record<string, string> = { "content-type": "application/json" };
  const body = provider === "openai"
    ? {
        model,
        messages: [
          { role: "system", content: systemPrompt },
          { role: "user", content: prompt }
        ]
      }
    : {
        model,
        stream: false,
        messages: [
          { role: "system", content: systemPrompt },
          { role: "user", content: prompt }
        ]
      };
  if (provider === "openai") headers.authorization = `Bearer ${apiKey}`;

  const response = await fetch(endpoint, {
    method: "POST",
    headers,
    body: JSON.stringify(body),
    signal: AbortSignal.timeout(90_000)
  });
  if (!response.ok) {
    throw new Error(`${provider === "openai" ? "OpenAI" : "Ollama"} request failed (${response.status}).`);
  }
  const payload: unknown = await response.json();
  let generated: unknown;
  if (typeof payload === "object" && payload !== null && "choices" in payload) {
    const choices = payload.choices;
    if (Array.isArray(choices) && choices.length > 0) {
      const choice = choices[0];
      if (typeof choice === "object" && choice !== null && "message" in choice) {
        const message = choice.message;
        if (typeof message === "object" && message !== null && "content" in message) {
          generated = message.content;
        }
      }
    }
  } else if (typeof payload === "object" && payload !== null && "message" in payload) {
    const message = payload.message;
    if (typeof message === "object" && message !== null && "content" in message) {
      generated = message.content;
    }
  }
  if (typeof generated !== "string" || !generated.trim()) {
    throw new Error("The selected provider returned no code.");
  }
  let source = generated.trim();
  const fenced = source.match(/^```(?:vk|vektkove)?\s*\n([\s\S]*?)\n```$/i);
  if (fenced) source = fenced[1];
  if (Buffer.byteLength(source, "utf8") > MAX_SOURCE_BYTES) {
    throw new Error("Generated code exceeds the 2 MB editor limit.");
  }

  const checked = await withTemporarySource(source, null, (file, directory) =>
    runExecutable(["check", file], directory)
  );
  return { source, valid: checked.exitCode === 0, output: checked.output };
}

function registerHandlers(): void {
  register("app:version", () => app.getVersion());
  register("project:open", async () => {
    const result = await dialog.showOpenDialog(mainWindow!, {
      properties: ["openDirectory", "createDirectory"]
    });
    if (result.canceled || !result.filePaths[0]) return null;
    return setProjectRoot(result.filePaths[0]);
  });
  register("project:current", () => currentProject());
  register("model:select", async () => {
    const result = await dialog.showOpenDialog(mainWindow!, {
      title: "Import 3D model (OBJ)",
      properties: ["openFile"],
      filters: [{ name: "Wavefront OBJ model", extensions: ["obj"] }]
    });
    if (result.canceled || !result.filePaths[0]) return null;
    const selected = result.filePaths[0];
    if (path.extname(selected).toLowerCase() !== ".obj") {
      throw new Error("The Windows emulator supports OBJ model files only.");
    }
    const info = await fs.stat(selected);
    if (!info.isFile()) throw new Error("The selected model is not a regular file.");
    return selected;
  });
  register("source:open", async () => {
    const result = await dialog.showOpenDialog(mainWindow!, {
      properties: ["openFile"],
      filters: [{ name: "Vektkove source", extensions: ["vk"] }]
    });
    if (result.canceled || !result.filePaths[0]) return null;
    const selected = result.filePaths[0];
    const linkInfo = await fs.lstat(selected);
    if (!linkInfo.isFile() || linkInfo.isSymbolicLink()) {
      throw new Error("The selected item is not a regular source file.");
    }
    const fileInfo = await fs.stat(selected);
    if (fileInfo.size > MAX_SOURCE_BYTES) {
      throw new Error("The selected file is larger than the 2 MB editor limit.");
    }
    const project = await setProjectRoot(path.dirname(selected));
    return {
      ...project,
      relativePath: path.basename(selected),
      source: await fs.readFile(selected, "utf8")
    };
  });
  register("source:read", async (rawPath) => {
    const relativePath = stringArgument(rawPath, "Source path", 4096);
    return readProjectSource(relativePath);
  });
  register("source:save", async (rawPath, rawSource, rawSaveAs) => {
    const relativePath = optionalPathArgument(rawPath);
    const source = stringArgument(rawSource, "Source", MAX_SOURCE_BYTES);
    if (typeof rawSaveAs !== "boolean") throw new Error("Save mode is invalid.");
    let destination: string;
    if (relativePath !== null && !rawSaveAs) {
      destination = await resolveProjectFile(relativePath);
    } else {
      const defaultName = relativePath
        ? path.basename(relativePath)
        : "program.vk";
      const result = await dialog.showSaveDialog(mainWindow!, {
        defaultPath: path.join(projectRoot ?? app.getPath("documents"), defaultName),
        filters: [{ name: "Vektkove source", extensions: ["vk"] }]
      });
      if (result.canceled || !result.filePath) {
        throw new Error("Save was canceled.");
      }
      destination = path.extname(result.filePath)
        ? result.filePath
        : `${result.filePath}.vk`;
    }
    const parent = await fs.realpath(path.dirname(destination));
    const target = path.join(parent, path.basename(destination));
    const temporary = path.join(parent, `.${path.basename(target)}.${randomUUID()}.tmp`);
    try {
      await fs.writeFile(temporary, source, { encoding: "utf8", flag: "wx" });
      await fs.rename(temporary, target);
    } finally {
      await fs.rm(temporary, { force: true });
    }
    if (!projectRoot || !isWithin(projectRoot, target)) {
      await setProjectRoot(parent);
    }
    const root = rootPath();
    return {
      root,
      entries: await listProjectEntries(),
      relativePath: path.relative(root, target),
      source
    };
  });
  register("project:create", async (rawParent, rawName, rawFolder) => {
    const parent = stringArgument(rawParent, "Parent folder", 4096);
    const name = stringArgument(rawName, "Name", 120);
    if (typeof rawFolder !== "boolean") throw new Error("Item type is invalid.");
    return createProjectItem(parent, name, rawFolder);
  });
  register("launcher:open", async (rawSource, rawPath, rawEmulate) => {
    const source = rawSource === null ? null : stringArgument(rawSource, "Source", MAX_SOURCE_BYTES);
    const relativePath = optionalPathArgument(rawPath);
    if (typeof rawEmulate !== "boolean") throw new Error("Emulator setting is invalid.");
    const file = relativePath ? await resolveProjectFile(relativePath) : null;
    openLauncher(source, file ? path.dirname(file) : projectRoot ?? os.tmpdir(), file ? path.basename(file) : null, rawEmulate);
  });
  register("program:compile", async (rawSource, rawPath) => {
    const source = stringArgument(rawSource, "Source", MAX_SOURCE_BYTES);
    const relativePath = optionalPathArgument(rawPath);
    const baseDirectory = relativePath
      ? path.dirname(await resolveProjectFile(relativePath))
      : projectRoot ?? app.getPath("documents");
    const result = await dialog.showSaveDialog(mainWindow!, {
      defaultPath: path.join(baseDirectory, "program.vkb"),
      filters: [{ name: "Vektkove bytecode", extensions: ["vkb"] }]
    });
    if (result.canceled || !result.filePath) return null;
    return withTemporarySource(source, relativePath, (file, directory) =>
      runExecutable(["compile", file, result.filePath], directory)
    );
  });
  register("program:run", async (rawSource, rawPath, rawEmulate, rawId) => {
    const source = stringArgument(rawSource, "Source", MAX_SOURCE_BYTES);
    const relativePath = optionalPathArgument(rawPath);
    if (typeof rawEmulate !== "boolean") throw new Error("Emulator setting is invalid.");
    const id = stringArgument(rawId, "Run ID", 80);
    if (!/^[\da-f-]{36}$/i.test(id)) throw new Error("Run ID is invalid.");
    return withTemporarySource(source, relativePath, (file, directory) =>
      runExecutable(
        ["run", file, ...(rawEmulate ? ["--emulate"] : [])],
        directory,
        id
      )
    );
  });
  register("program:stop", (rawId) => {
    const id = stringArgument(rawId, "Run ID", 80);
    const child = runningProcesses.get(id);
    if (child && !child.killed) child.kill();
  });
  register("manual:read", async () => {
    const manualPath = app.isPackaged
      ? path.join(process.resourcesPath, "MANUAL.md")
      : path.resolve(app.getAppPath(), "..", "MANUAL.md");
    return fs.readFile(manualPath, "utf8");
  });
  register("ai:generate", async (rawRequest) => {
    if (typeof rawRequest !== "object" || rawRequest === null) {
      throw new Error("AI generation request is invalid.");
    }
    const fields = rawRequest as Record<string, unknown>;
    if (
      (fields.provider !== "openai" && fields.provider !== "ollama") ||
      typeof fields.model !== "string" ||
      typeof fields.prompt !== "string" ||
      typeof fields.apiKey !== "string"
    ) {
      throw new Error("AI generation request is invalid.");
    }
    const request: AIRequest = {
      provider: fields.provider,
      model: fields.model,
      prompt: fields.prompt,
      apiKey: fields.apiKey
    };
    return generateAI(request);
  });
}

function createWindow(): void {
  mainWindow = new BrowserWindow({
    width: 1280,
    height: 820,
    minWidth: 920,
    minHeight: 620,
    title: `Vektkove ${app.getVersion()}`,
    backgroundColor: "#111827",
    webPreferences: {
      preload: path.join(__dirname, "preload.cjs"),
      contextIsolation: true,
      nodeIntegration: false,
      sandbox: true
    }
  });
  mainWindow.loadFile(path.join(app.getAppPath(), "index.html"));
  mainWindow.webContents.on("will-prevent-unload", (event) => {
    if (!mainWindow) return;
    const choice = dialog.showMessageBoxSync(mainWindow, {
      type: "warning",
      buttons: ["Cancel", "Discard"],
      defaultId: 0,
      cancelId: 0,
      message: "Discard unsaved changes?",
      detail: "Your changes will be lost if you close the editor."
    });
    if (choice === 1) event.preventDefault();
  });
  mainWindow.on("closed", () => {
    mainWindow = null;
  });
}

Menu.setApplicationMenu(null);
app.whenReady().then(() => {
  registerHandlers();
  registerLauncherHandlers();
  const requested = requestedSourceFile();
  if (requested) {
    openLauncherForFile(requested).catch((error: unknown) => {
      dialog.showErrorBox("Vektkove", error instanceof Error ? error.message : String(error));
      app.quit();
    });
    return;
  }
  createWindow();
  app.on("activate", () => {
    if (BrowserWindow.getAllWindows().length === 0) createWindow();
  });
});

app.on("before-quit", () => {
  for (const child of runningProcesses.values()) {
    if (!child.killed) child.kill();
  }
});

app.on("window-all-closed", () => {
  if (process.platform !== "darwin") app.quit();
});
