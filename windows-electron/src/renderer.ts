import {
  createFormTemplate,
  createGameTemplate,
  GAME_TEMPLATE_NAME,
  FORM_TEMPLATES,
  generateSceneSource,
  generateUISource,
  type SceneObjectSpec,
  type UIElementSpec
} from "./shared";
import type {
  AIRequest,
  AIResult,
  OpenSourceResult,
  ProcessOutput,
  ProjectEntry,
  ProjectState
} from "./contracts";

function byId<T extends HTMLElement>(id: string): T {
  const found = document.getElementById(id);
  if (!found) throw new Error(`Missing application element: ${id}`);
  return found as T;
}

function errorText(error: unknown): string {
  return error instanceof Error ? error.message : String(error);
}

const editor = byId<HTMLTextAreaElement>("source-editor");
const sourceName = byId<HTMLElement>("source-name");
const statusMessage = byId<HTMLElement>("status-message");
const outputView = byId<HTMLElement>("program-output");
const lineNumbers = byId<HTMLElement>("line-numbers");
const projectName = byId<HTMLElement>("project-name");
const fileTree = byId<HTMLElement>("file-tree");
const stopButton = byId<HTMLButtonElement>("stop-code");
const emulateCheckbox = byId<HTMLInputElement>("emulate-ui");
const makerDialog = byId<HTMLDialogElement>("maker-dialog");
const aiDialog = byId<HTMLDialogElement>("ai-dialog");

let project: ProjectState | null = null;
let currentRelativePath: string | null = null;
let documentRevision = 0;
let selectedFolder = "";
let savedSource = "";
let manualSource = "";
let outputText = "";
let activeRunId: string | null = null;
let activeRunOutput = "";
let editorFontSize = 15;
let makerMode: "ui" | "scene" = "ui";
let makerControls: UIElementSpec[] = [];
let sceneObjects: SceneObjectSpec[] = [];
let aiEditorSnapshot = "";
let generatedAI: AIResult | null = null;

function setStatus(message: string, isError = false): void {
  statusMessage.textContent = message;
  statusMessage.classList.toggle("error", isError);
}

function setOutput(message: string): void {
  outputText = message;
  outputView.textContent = message;
  outputView.scrollTop = outputView.scrollHeight;
}

function appendOutput(message: string): void {
  outputText += message;
  if (outputText.length > 2_000_000) {
    outputText = `${outputText.slice(-1_900_000)}\n[Earlier output omitted.]`;
  }
  outputView.textContent = outputText;
  outputView.scrollTop = outputView.scrollHeight;
}

function updateSourceLabel(): void {
  const name = currentRelativePath?.split(/[\\/]/).at(-1) ?? "UNTITLED";
  sourceName.textContent =
    `SOURCE / ${name}${editor.value !== savedSource ? " *" : ""}`;
}

function updateLineStatus(): void {
  const beforeCursor = editor.value.slice(0, editor.selectionStart);
  const line = beforeCursor.split("\n").length;
  const total = Math.max(1, editor.value.split("\n").length);
  byId<HTMLElement>("line-status").textContent = `Line ${line} / ${total}`;
  const count = Math.max(1, total);
  lineNumbers.textContent = Array.from({ length: count }, (_, index) =>
    String(index + 1)
  ).join("\n");
  lineNumbers.scrollTop = editor.scrollTop;
}

function updateDirtyState(): void {
  updateSourceLabel();
  updateLineStatus();
}

function confirmDiscard(): boolean {
  if (editor.value === savedSource) return true;
  return window.confirm("Discard unsaved changes to this Vektkove program?");
}

function setSource(result: OpenSourceResult): void {
  documentRevision++;
  project = { root: result.root, entries: result.entries };
  currentRelativePath = result.relativePath;
  editor.value = result.source;
  savedSource = result.source;
  renderProject(project);
  updateDirtyState();
  setStatus(`Opened ${result.relativePath}.`);
}

function renderProject(state: ProjectState | null): void {
  project = state;
  selectedFolder = "";
  fileTree.replaceChildren();
  if (!state) {
    projectName.textContent = "No project folder open";
    const empty = document.createElement("p");
    empty.className = "tree-empty";
    empty.textContent = "Open a project folder to browse and edit its .vk files.";
    fileTree.append(empty);
    return;
  }

  projectName.textContent = state.root.split(/[\\/]/).at(-1) ?? state.root;
  const rootList = document.createElement("ul");
  for (const entry of state.entries) rootList.append(renderEntry(entry));
  fileTree.append(rootList);
  const selectedFile = currentRelativePath
    ? fileTree.querySelector<HTMLButtonElement>(
        `.file-entry[data-path="${CSS.escape(currentRelativePath)}"]`
      )
    : null;
  selectedFile?.classList.add("selected");
}

function renderEntry(entry: ProjectEntry): HTMLLIElement {
  const item = document.createElement("li");
  if (entry.kind === "directory") {
    const details = document.createElement("details");
    const summary = document.createElement("summary");
    summary.textContent = entry.name;
    summary.dataset.path = entry.path;
    summary.addEventListener("click", () => {
      selectedFolder = entry.path;
      fileTree.querySelectorAll("summary").forEach((node) => {
        node.classList.toggle("selected", node === summary);
      });
    });
    details.append(summary);
    const children = document.createElement("ul");
    for (const child of entry.children ?? []) {
      children.append(renderEntry(child));
    }
    details.append(children);
    item.append(details);
    return item;
  }

  const button = document.createElement("button");
  button.type = "button";
  button.className = "file-entry";
  button.textContent = entry.name;
  button.dataset.path = entry.path;
  button.addEventListener("click", () => {
    void openSource(entry.path).catch((error: unknown) => setStatus(errorText(error), true));
  });
  item.append(button);
  return item;
}

async function openSource(relativePath: string): Promise<void> {
  if (!confirmDiscard()) return;
  const result = await window.vektkove.readSource(relativePath);
  setSource(result);
}

async function refreshProject(): Promise<void> {
  const state = await window.vektkove.currentProject();
  renderProject(state);
}

async function openProject(): Promise<void> {
  if (!confirmDiscard()) return;
  const state = await window.vektkove.openProject();
  if (!state) return;
  renderProject(state);
  currentRelativePath = null;
  documentRevision++;
  editor.value = "";
  savedSource = "";
  updateDirtyState();
  setStatus(`Opened project ${state.root}.`);
}

async function openFile(): Promise<void> {
  if (!confirmDiscard()) return;
  const result = await window.vektkove.openFile();
  if (result) setSource(result);
}

async function saveSource(saveAs = false): Promise<void> {
  const sourceToSave = editor.value;
  const revision = documentRevision;
  const result = await window.vektkove.saveSource(
    currentRelativePath,
    sourceToSave,
    saveAs
  );
  if (revision !== documentRevision) {
    setStatus(`Saved ${result.relativePath}; the current editor was not changed.`);
    return;
  }
  project = { root: result.root, entries: result.entries };
  currentRelativePath = result.relativePath;
  savedSource = result.source;
  renderProject(project);
  updateDirtyState();
  setStatus(`Saved ${result.relativePath}.`);
}

async function createProjectItem(folder: boolean): Promise<void> {
  if (!project) {
    setStatus("Open a project folder first.", true);
    return;
  }
  if (!folder && !confirmDiscard()) return;
  const dialog = byId<HTMLDialogElement>("create-item-dialog");
  const nameInput = byId<HTMLInputElement>("create-item-name");
  byId<HTMLElement>("create-item-title").textContent = folder ? "New folder" : "New Vektkove file";
  nameInput.value = folder ? "folder" : "program.vk";
  const requestedName = await new Promise<string | null>((resolve) => {
    dialog.addEventListener("close", () => {
      resolve(dialog.returnValue === "create" ? nameInput.value : null);
    }, { once: true });
    dialog.returnValue = "";
    dialog.showModal();
    nameInput.select();
  });
  if (requestedName === null) return;
  const result = await window.vektkove.createProjectItem(
    selectedFolder,
    requestedName,
    folder
  );
  renderProject(result);
  if (!folder) {
    const created = await window.vektkove.readSource(result.createdPath);
    setSource(created);
  } else {
    selectedFolder = result.createdPath;
    setStatus(`Created folder ${result.createdPath}.`);
  }
}

async function runProgram(source: string, emulate: boolean): Promise<void> {
  if (activeRunId) throw new Error("Stop the current program before starting another.");
  const id = crypto.randomUUID();
  activeRunId = id;
  activeRunOutput = "";
  stopButton.disabled = false;
  setOutput("");
  setStatus(emulate ? "Running with UI emulation..." : "Running...");
  try {
    const result = await window.vektkove.runSource(
      source,
      currentRelativePath,
      emulate,
      id
    );
    if (activeRunId !== id) return;
    if (!activeRunOutput) {
      appendOutput(result.output || "Finished with no output.\n");
    }
    setStatus(
      result.exitCode === 0
        ? "Program finished successfully."
        : `Program exited with code ${result.exitCode}.`,
      result.exitCode !== 0
    );
  } finally {
    if (activeRunId === id) activeRunId = null;
    stopButton.disabled = true;
  }
}

async function compileSource(): Promise<void> {
  setOutput("");
  setStatus("Compiling source...");
  const result = await window.vektkove.compileSource(
    editor.value,
    currentRelativePath
  );
  if (!result) {
    setStatus("Compile output was not selected.");
    return;
  }
  setOutput(result.output || (result.exitCode === 0 ? "Compilation complete." : ""));
  setStatus(
    result.exitCode === 0
      ? "Compilation completed."
      : `Compilation failed with code ${result.exitCode}.`,
    result.exitCode !== 0
  );
}

function switchWorkspaceTab(tab: "editor" | "manual"): void {
  const editorTab = byId<HTMLButtonElement>("editor-tab");
  const manualTab = byId<HTMLButtonElement>("manual-tab");
  const editorPanel = byId<HTMLElement>("editor-panel");
  const manualPanel = byId<HTMLElement>("manual-panel");
  const isEditor = tab === "editor";
  editorTab.classList.toggle("active", isEditor);
  manualTab.classList.toggle("active", !isEditor);
  editorTab.setAttribute("aria-selected", String(isEditor));
  manualTab.setAttribute("aria-selected", String(!isEditor));
  editorPanel.hidden = !isEditor;
  manualPanel.hidden = isEditor;
  if (!isEditor) void loadManual().catch((error: unknown) => setStatus(errorText(error), true));
}

async function loadManual(): Promise<void> {
  if (!manualSource) {
    manualSource = await window.vektkove.manual();
  }
  renderManual();
}

function renderManual(): void {
  const query = byId<HTMLInputElement>("manual-search").value.trim().toLowerCase();
  const lines = manualSource.split("\n");
  const displayed = query
    ? lines
        .map((line, index) => ({ line, index }))
        .filter(({ line }) => line.toLowerCase().includes(query))
        .map(({ line, index }) => `${index + 1}: ${line}`)
    : lines;
  byId<HTMLElement>("manual-content").textContent = displayed.join("\n") ||
    "No manual lines match this search.";
}

function readNumber(id: string): number {
  const input = byId<HTMLInputElement>(id);
  if (input.value.trim() === "") return Number.NaN;
  return input.valueAsNumber;
}

function currentMakerSource(): string {
  const title = byId<HTMLInputElement>("maker-window-title").value;
  const width = readNumber("maker-width");
  const height = readNumber("maker-height");
  if (makerMode === "ui") {
    return generateUISource({ title, width, height, elements: makerControls });
  }
  return generateSceneSource({
    title,
    width,
    height,
    cameraX: readNumber("camera-x"),
    cameraY: readNumber("camera-y"),
    cameraZ: readNumber("camera-z"),
    gravityX: readNumber("gravity-x"),
    gravityY: readNumber("gravity-y"),
    gravityZ: readNumber("gravity-z"),
    objects: sceneObjects
  });
}

function refreshMakerSource(): void {
  const preview = byId<HTMLElement>("maker-source");
  const error = byId<HTMLElement>("maker-error");
  renderDesignerCanvas();
  try {
    preview.textContent = currentMakerSource();
    error.textContent = "";
  } catch (reason) {
    preview.textContent = "";
    error.textContent = errorText(reason);
  }
}

function uniqueControlId(base: string): string {
  const ids = new Set(makerControls.map((element) => element.id));
  let candidate = base;
  let suffix = 2;
  while (ids.has(candidate)) candidate = `${base}_${suffix++}`;
  return candidate;
}

function addMakerControl(type: UIElementSpec["type"]): void {
  const y = 18 + makerControls.length * 42;
  makerControls.push({
    type,
    text: type === "label" ? "Label" : type === "input" ? "Your name" : type === "button" ? "Button" : type === "circle2d" ? "Circle" : "Rectangle",
    x: 20,
    y,
    width: type === "button" ? 140 : type === "circle2d" ? 36 : type === "rect2d" ? 60 : 220,
    height: type === "circle2d" ? 36 : type === "rect2d" ? 30 : 32,
    message: type === "button" ? "Button clicked" : undefined,
    id: uniqueControlId(`${type}${makerControls.length + 1}`),
    color: "#dce7f5",
    binding: ""
  });
  renderMakerControls();
  refreshMakerSource();
}

function renderDesignerCanvas(): void {
  const canvas = byId<HTMLElement>("designer-canvas");
  const width = readNumber("maker-width");
  const height = readNumber("maker-height");
  const grid = readNumber("designer-grid");
  canvas.replaceChildren();
  if (!(width > 0 && width <= 10000 && height > 0 && height <= 10000)) return;
  canvas.style.width = `${width}px`;
  canvas.style.height = `${height}px`;
  const gridSize = grid >= 4 && grid <= 40 ? grid : 8;
  canvas.style.backgroundSize = `${gridSize}px ${gridSize}px`;
  makerControls.forEach((element, index) => {
    if (![element.x, element.y, element.width, element.height].every(Number.isFinite)) return;
    const control = document.createElement("div");
    control.className = "designer-control";
    control.dataset.type = element.type;
    control.style.left = `${element.x}px`;
    control.style.top = `${element.y}px`;
    control.style.width = `${Math.max(1, element.width)}px`;
    control.style.height = `${Math.max(1, element.height)}px`;
    control.style.backgroundColor = element.color ?? "#dce7f5";
    control.textContent = element.text;
    control.setAttribute("aria-label", `${element.type}: ${element.text}`);
    const resize = document.createElement("span");
    resize.className = "designer-resize";
    resize.title = "Resize";
    control.append(resize);
    control.addEventListener("pointerdown", (event) => {
      if (event.button !== 0) return;
      event.preventDefault();
      const resizing = event.target === resize;
      const startX = event.clientX;
      const startY = event.clientY;
      const original = { x: element.x, y: element.y, width: element.width, height: element.height };
      const snap = byId<HTMLInputElement>("designer-snap").checked;
      const round = (value: number): number =>
        snap ? Math.round(value / gridSize) * gridSize : Math.round(value);
      const onMove = (move: PointerEvent): void => {
        const dx = move.clientX - startX;
        const dy = move.clientY - startY;
        if (resizing) {
          element.width = Math.max(1, Math.min(width - element.x, round(original.width + dx)));
          element.height = Math.max(1, Math.min(height - element.y, round(original.height + dy)));
        } else {
          element.x = Math.max(0, Math.min(width - element.width, round(original.x + dx)));
          element.y = Math.max(0, Math.min(height - element.height, round(original.y + dy)));
        }
        control.style.left = `${element.x}px`;
        control.style.top = `${element.y}px`;
        control.style.width = `${element.width}px`;
        control.style.height = `${element.height}px`;
      };
      const onUp = (): void => {
        window.removeEventListener("pointermove", onMove);
        window.removeEventListener("pointerup", onUp);
        window.removeEventListener("pointercancel", onUp);
        renderMakerControls();
        refreshMakerSource();
      };
      window.addEventListener("pointermove", onMove);
      window.addEventListener("pointerup", onUp);
      window.addEventListener("pointercancel", onUp);
    });
    canvas.append(control);
  });
}

function makeInput(value: string, label: string, numeric: boolean): HTMLInputElement {
  const input = document.createElement("input");
  input.setAttribute("aria-label", label);
  input.value = value;
  if (numeric) {
    input.type = "number";
    input.step = "1";
  }
  return input;
}

function renderMakerControls(): void {
  const list = byId<HTMLElement>("maker-controls");
  list.replaceChildren();
  makerControls.forEach((element, index) => {
    const row = document.createElement("div");
    row.className = "maker-row";

    const type = document.createElement("select");
    type.setAttribute("aria-label", "Control type");
    for (const option of ["label", "input", "button", "circle2d", "rect2d"] as const) {
      const item = document.createElement("option");
      item.value = option;
      item.textContent = option;
      item.selected = element.type === option;
      type.append(item);
    }
    type.addEventListener("change", () => {
      element.type = type.value as UIElementSpec["type"];
      element.message = element.type === "button" ? element.text : undefined;
      if (element.type === "button") element.binding = "";
      renderMakerControls();
      refreshMakerSource();
    });
    row.append(type);

    const text = makeInput(element.text, "Control text", false);
    text.addEventListener("input", () => {
      element.text = text.value;
      if (element.type === "button" && !element.message) {
        element.message = element.text;
      }
      refreshMakerSource();
    });
    row.append(text);

    const fields: Array<["x" | "y" | "width" | "height", string]> = [
      ["x", "X"],
      ["y", "Y"],
      ["width", "Width"],
      ["height", "Height"]
    ];
    for (const [field, label] of fields) {
      const input = makeInput(String(element[field]), label, true);
      input.addEventListener("input", () => {
        element[field] = input.valueAsNumber;
        refreshMakerSource();
      });
      row.append(input);
    }
    const message = makeInput(element.message ?? element.text, "Button message", false);
    message.placeholder = "Button message";
    message.hidden = element.type !== "button";
    message.addEventListener("input", () => {
      element.message = message.value;
      refreshMakerSource();
    });
    row.append(message);

    const remove = document.createElement("button");
    remove.type = "button";
    remove.textContent = "×";
    remove.title = "Remove control";
    remove.addEventListener("click", () => {
      makerControls.splice(index, 1);
      renderMakerControls();
      refreshMakerSource();
    });
    row.append(remove);
    list.append(row);

    const properties = document.createElement("div");
    properties.className = "maker-properties";
    const id = makeInput(element.id ?? "", "Control ID", false);
    id.placeholder = "ID";
    id.addEventListener("input", () => {
      element.id = id.value;
      refreshMakerSource();
    });
    const binding = makeInput(element.binding ?? "", "Binding variable", false);
    binding.placeholder = "Binding variable (optional)";
    binding.disabled = element.type === "button";
    binding.addEventListener("input", () => {
      element.binding = binding.value;
      refreshMakerSource();
    });
    const color = document.createElement("input");
    color.type = "color";
    color.value = element.color ?? "#dce7f5";
    color.setAttribute("aria-label", "Control color");
    color.addEventListener("input", () => {
      element.color = color.value;
      refreshMakerSource();
    });
    const duplicate = document.createElement("button");
    duplicate.type = "button";
    duplicate.textContent = "Duplicate";
    duplicate.addEventListener("click", () => {
      const grid = readNumber("designer-grid");
      const offset = Number.isFinite(grid) && grid >= 4 && grid <= 40 ? grid : 8;
      makerControls.splice(index + 1, 0, {
        ...element,
        id: uniqueControlId(`${element.id || element.type}_copy`),
        x: Math.max(0, Math.min(readNumber("maker-width") - element.width, element.x + offset)),
        y: Math.max(0, Math.min(readNumber("maker-height") - element.height, element.y + offset))
      });
      renderMakerControls();
      refreshMakerSource();
    });
    properties.append(id, binding, color, duplicate);
    list.append(properties);
  });
}

function addSceneObject(type: SceneObjectSpec["type"]): void {
  const used = new Set(sceneObjects.map((object) => object.id));
  let suffix = sceneObjects.length + 1;
  while (used.has(`${type}${suffix}`)) suffix++;
  sceneObjects.push({
    type,
    x: (sceneObjects.length % 3) * 2 - 2,
    y: 0,
    z: 0,
    size: type === "box" ? 2 : 1,
    color: type === "box" ? "#F15B40" : "#38A6D8",
    id: `${type}${suffix}`
  });
  renderSceneObjects();
  refreshMakerSource();
}

function renderSceneObjects(): void {
  const list = byId<HTMLElement>("maker-objects");
  list.replaceChildren();
  sceneObjects.forEach((object, index) => {
    const row = document.createElement("div");
    row.className = "maker-row scene-row";
    const type = document.createElement("span");
    type.textContent = object.type === "model"
      ? object.path?.split(/[\\/]/).at(-1) ?? "model"
      : object.type;
    if (object.path) type.title = object.path;
    row.append(type);

    const fields: Array<["x" | "y" | "z" | "size", string]> = [
      ["x", "X"],
      ["y", "Y"],
      ["z", "Z"],
      ["size", "Size"]
    ];
    for (const [field, label] of fields) {
      const input = makeInput(String(object[field]), label, true);
      input.addEventListener("input", () => {
        object[field] = input.valueAsNumber;
        refreshMakerSource();
      });
      row.append(input);
    }
    const color = document.createElement("input");
    color.type = "color";
    color.value = object.color;
    color.setAttribute("aria-label", "Object color");
    color.addEventListener("input", () => {
      object.color = color.value;
      refreshMakerSource();
    });
    row.append(color);

    const remove = document.createElement("button");
    remove.type = "button";
    remove.textContent = "×";
    remove.title = "Remove scene object";
    remove.addEventListener("click", () => {
      sceneObjects.splice(index, 1);
      renderSceneObjects();
      refreshMakerSource();
    });
    row.append(remove);
    list.append(row);

    const properties = document.createElement("div");
    properties.className = "maker-properties";
    const id = makeInput(object.id ?? "", "Object ID", false);
    id.placeholder = "Object ID";
    id.addEventListener("input", () => {
      object.id = id.value;
      refreshMakerSource();
    });
    properties.append(id);
    const physicsFields: Array<["mass" | "bounce" | "vx" | "vy" | "vz" | "spin", string]> = [
      ["mass", "Mass"], ["bounce", "Bounce"], ["vx", "VX"],
      ["vy", "VY"], ["vz", "VZ"], ["spin", "Spin seconds"]
    ];
    for (const [field, label] of physicsFields) {
      const input = makeInput(object[field] === undefined ? "" : String(object[field]), label, true);
      input.placeholder = label;
      input.step = "any";
      input.addEventListener("input", () => {
        object[field] = input.value === "" ? undefined : input.valueAsNumber;
        refreshMakerSource();
      });
      properties.append(input);
    }
    list.append(properties);
  });
}

function setMakerMode(mode: "ui" | "scene"): void {
  makerMode = mode;
  const isUI = mode === "ui";
  byId<HTMLElement>("maker-title").textContent = isUI
    ? "Vektkove UI Maker"
    : "Vektkove 3D Editor";
  byId<HTMLElement>("maker-ui-panel").hidden = !isUI;
  byId<HTMLElement>("maker-3d-panel").hidden = isUI;
  byId<HTMLButtonElement>("maker-ui-mode").classList.toggle("active", isUI);
  byId<HTMLButtonElement>("maker-3d-mode").classList.toggle("active", !isUI);
  byId<HTMLButtonElement>("maker-ui-mode").setAttribute("aria-selected", String(isUI));
  byId<HTMLButtonElement>("maker-3d-mode").setAttribute("aria-selected", String(!isUI));
  refreshMakerSource();
}

function showMaker(mode: "ui" | "scene"): void {
  setMakerMode(mode);
  if (!makerDialog.open) makerDialog.showModal();
}

function applyMakerSource(): void {
  if (!confirmDiscard()) return;
  try {
    editor.value = currentMakerSource();
  } catch (reason) {
    byId<HTMLElement>("maker-error").textContent = errorText(reason);
    return;
  }
  currentRelativePath = null;
  documentRevision++;
  savedSource = "";
  makerDialog.close();
  switchWorkspaceTab("editor");
  updateDirtyState();
  setStatus("Generated source added to the editor. Save it as a .vk file.");
}

async function previewMakerSource(): Promise<void> {
  const source = currentMakerSource();
  makerDialog.close();
  switchWorkspaceTab("editor");
  try {
    await runProgram(source, true);
  } catch (reason) {
    byId<HTMLElement>("maker-error").textContent = errorText(reason);
  } finally {
    if (!makerDialog.open) makerDialog.showModal();
  }
}

function openAIDialog(): void {
  generatedAI = null;
  byId<HTMLElement>("ai-review").hidden = true;
  byId<HTMLElement>("ai-error").textContent = "";
  byId<HTMLButtonElement>("ai-use").disabled = true;
  aiEditorSnapshot = editor.value;
  aiDialog.showModal();
}

function updateAIProvider(): void {
  const provider = byId<HTMLSelectElement>("ai-provider").value;
  const openAI = provider === "openai";
  byId<HTMLElement>("ai-key-label").hidden = !openAI;
  byId<HTMLInputElement>("ai-model").value = openAI
    ? "gpt-4o-mini"
    : "qwen2.5-coder:latest";
}

async function generateAI(): Promise<void> {
  const error = byId<HTMLElement>("ai-error");
  const key = byId<HTMLInputElement>("ai-key");
  const request: AIRequest = {
    provider: byId<HTMLSelectElement>("ai-provider").value as AIRequest["provider"],
    model: byId<HTMLInputElement>("ai-model").value,
    prompt: byId<HTMLTextAreaElement>("ai-request").value,
    apiKey: key.value
  };
  key.value = "";
  error.textContent = "";
  byId<HTMLButtonElement>("ai-generate").disabled = true;
  byId<HTMLElement>("ai-review").hidden = true;
  try {
    generatedAI = await window.vektkove.generateCode(request);
    byId<HTMLElement>("ai-source").textContent = generatedAI.source;
    byId<HTMLElement>("ai-validation").textContent = generatedAI.valid
      ? "Vektkove check passed. Review the source before applying it."
      : `Vektkove check failed:\n${generatedAI.output}`;
    byId<HTMLElement>("ai-review").hidden = false;
    byId<HTMLButtonElement>("ai-use").disabled = !generatedAI.valid;
    if (editor.value !== aiEditorSnapshot) {
      error.textContent = "The editor changed while code was being generated; it was not applied.";
      byId<HTMLButtonElement>("ai-use").disabled = true;
    }
  } catch (reason) {
    error.textContent = errorText(reason);
  } finally {
    key.value = "";
    byId<HTMLButtonElement>("ai-generate").disabled = false;
  }
}

function useGeneratedAI(): void {
  if (!generatedAI?.valid) return;
  if (editor.value !== aiEditorSnapshot) {
    byId<HTMLElement>("ai-error").textContent =
      "The editor changed after generation. Generate again to avoid replacing newer work.";
    return;
  }
  editor.value = generatedAI.source;
  currentRelativePath = null;
  documentRevision++;
  savedSource = "";
  aiDialog.close();
  switchWorkspaceTab("editor");
  updateDirtyState();
  setStatus("Generated code inserted. Review it before running.");
}

function handleProcessOutput(message: ProcessOutput): void {
  if (message.id !== activeRunId) return;
  activeRunOutput += message.text;
  appendOutput(message.text);
}

function bindClick(id: string, handler: () => void | Promise<void>): void {
  byId<HTMLButtonElement>(id).addEventListener("click", () => {
    void Promise.resolve().then(handler).catch((error: unknown) => {
      setStatus(errorText(error), true);
    });
  });
}

function bindInput(id: string, handler: () => void): void {
  byId<HTMLInputElement>(id).addEventListener("input", handler);
}

bindClick("new-file", () => {
  if (!confirmDiscard()) return;
  currentRelativePath = null;
  documentRevision++;
  editor.value = "";
  savedSource = "";
  updateDirtyState();
  setOutput("");
  setStatus("New program.");
});
bindClick("open-file", openFile);
bindClick("open-project", openProject);
bindClick("save-file", () => saveSource());
bindClick("compile-code", compileSource);
bindClick("test-code", () => window.vektkove.openLauncher(editor.value, currentRelativePath, emulateCheckbox.checked));
bindClick("open-launcher", () => window.vektkove.openLauncher(null, null, true));
bindClick("stop-code", async () => {
  if (activeRunId) await window.vektkove.stopProcess(activeRunId);
});
bindClick("new-project-file", () => createProjectItem(false));
bindClick("new-project-folder", () => createProjectItem(true));
bindClick("refresh-project", refreshProject);
bindClick("editor-tab", () => switchWorkspaceTab("editor"));
bindClick("manual-tab", () => switchWorkspaceTab("manual"));
bindClick("clear-output", () => setOutput(""));
bindClick("text-smaller", () => {
  editorFontSize = Math.max(12, editorFontSize - 1);
  document.documentElement.style.setProperty("--editor-font-size", `${editorFontSize}px`);
});
bindClick("text-larger", () => {
  editorFontSize = Math.min(30, editorFontSize + 1);
  document.documentElement.style.setProperty("--editor-font-size", `${editorFontSize}px`);
});
bindClick("open-maker", () => showMaker("ui"));
bindClick("open-3d", () => showMaker("scene"));
bindClick("maker-close", () => makerDialog.close());
bindClick("maker-ui-mode", () => setMakerMode("ui"));
bindClick("maker-3d-mode", () => setMakerMode("scene"));
bindClick("add-label", () => addMakerControl("label"));
bindClick("add-input", () => addMakerControl("input"));
bindClick("add-button", () => addMakerControl("button"));
bindClick("add-circle2d", () => addMakerControl("circle2d"));
bindClick("add-rect2d", () => addMakerControl("rect2d"));
bindClick("add-box", () => addSceneObject("box"));
bindClick("add-sphere", () => addSceneObject("sphere"));
bindClick("add-cylinder", () => addSceneObject("cylinder"));
bindClick("add-cone", () => addSceneObject("cone"));
bindClick("add-torus", () => addSceneObject("torus"));
bindClick("add-plane", () => addSceneObject("plane"));
bindClick("import-model", async () => {
  const modelPath = await window.vektkove.selectModel();
  if (!modelPath) return;
  addSceneObject("model");
  sceneObjects[sceneObjects.length - 1].path = modelPath;
  renderSceneObjects();
  refreshMakerSource();
});
bindClick("maker-apply", applyMakerSource);
bindClick("maker-preview", previewMakerSource);
bindClick("open-ai", openAIDialog);
bindClick("ai-close", () => aiDialog.close());
bindClick("ai-generate", generateAI);
bindClick("ai-use", useGeneratedAI);
byId<HTMLSelectElement>("ai-provider").addEventListener("change", updateAIProvider);
const templateSelect = byId<HTMLSelectElement>("designer-template");
for (const name of [GAME_TEMPLATE_NAME, ...Object.keys(FORM_TEMPLATES)]) {
  const option = document.createElement("option");
  option.value = name;
  option.textContent = name;
  templateSelect.append(option);
}
templateSelect.addEventListener("change", () => {
  const name = templateSelect.value;
  templateSelect.value = "";
  const isGame = name === GAME_TEMPLATE_NAME;
  if (!isGame && !Object.hasOwn(FORM_TEMPLATES, name)) return;
  if (makerControls.length && !window.confirm("Replace the current UI design with this starter layout?")) return;
  const spec = isGame ? createGameTemplate() : createFormTemplate(name as keyof typeof FORM_TEMPLATES);
  makerControls = spec.elements;
  byId<HTMLInputElement>("maker-window-title").value = spec.title;
  byId<HTMLInputElement>("maker-width").value = String(spec.width);
  byId<HTMLInputElement>("maker-height").value = String(spec.height);
  renderMakerControls();
  refreshMakerSource();
});
bindInput("manual-search", renderManual);

for (const id of [
  "maker-window-title",
  "maker-width",
  "maker-height",
  "camera-x",
  "camera-y",
  "camera-z",
  "gravity-x",
  "gravity-y",
  "gravity-z",
  "designer-grid"
]) {
  byId<HTMLInputElement>(id).addEventListener("input", refreshMakerSource);
}

editor.addEventListener("input", updateDirtyState);
window.addEventListener("beforeunload", (event) => {
  if (editor.value !== savedSource) event.returnValue = false;
});
editor.addEventListener("click", updateLineStatus);
editor.addEventListener("keyup", updateLineStatus);
editor.addEventListener("scroll", () => {
  lineNumbers.scrollTop = editor.scrollTop;
});
window.vektkove.onProcessOutput(handleProcessOutput);

document.addEventListener("keydown", (event) => {
  if (!(event.ctrlKey || event.metaKey)) return;
  const key = event.key.toLowerCase();
  if (key === "s") {
    event.preventDefault();
    void saveSource().catch((error: unknown) => setStatus(errorText(error), true));
  } else if (key === "o" && event.shiftKey) {
    event.preventDefault();
    void openProject().catch((error: unknown) => setStatus(errorText(error), true));
  } else if (key === "o") {
    event.preventDefault();
    void openFile().catch((error: unknown) => setStatus(errorText(error), true));
  } else if (key === "n") {
    event.preventDefault();
    byId<HTMLButtonElement>("new-file").click();
  } else if (key === "r") {
    event.preventDefault();
    byId<HTMLButtonElement>("test-code").click();
  }
});

editor.value =
  '# Your first Vektkove program\n' +
  'text greeting "Hello from Vektkove"\n' +
  'out $greeting\n' +
  'set total 2\n' +
  'add total 3\n' +
  'out $total\n' +
  'halt\n';
savedSource = editor.value;
updateDirtyState();
renderProject(null);
refreshMakerSource();
void window.vektkove.version().then((version) => {
  byId<HTMLElement>("app-version").textContent = version;
  document.title = `Vektkove ${version}`;
}).catch((error: unknown) => setStatus(errorText(error), true));
void window.vektkove.currentProject().then(renderProject).catch((error: unknown) => {
  setStatus(errorText(error), true);
});
