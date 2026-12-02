import type { LauncherState, ProcessOutput } from "./contracts";

function element<T extends HTMLElement>(id: string): T {
  const found = document.getElementById(id);
  if (!found) throw new Error(`Missing launcher element: ${id}`);
  return found as T;
}

const openButton = element<HTMLButtonElement>("launcher-open");
const runButton = element<HTMLButtonElement>("launcher-run");
const stopButton = element<HTMLButtonElement>("launcher-stop");
const emulate = element<HTMLInputElement>("launcher-emulate");
const fileLabel = element<HTMLElement>("launcher-file");
const status = element<HTMLElement>("launcher-status");
const output = element<HTMLElement>("launcher-output");
let hasSource = false;
let activeId: string | null = null;
let receivedOutput = false;

function showState(state: LauncherState): void {
  hasSource = state.hasSource;
  runButton.disabled = !hasSource || activeId !== null;
  fileLabel.textContent = state.fileName ?? (hasSource ? "Current editor contents" : "Open a .vk file to test it.");
}

function reportError(reason: unknown): void {
  status.textContent = reason instanceof Error ? reason.message : String(reason);
  status.classList.add("error");
}

function appendOutput(text: string): void {
  output.textContent += text;
  if (output.textContent.length > 2_000_000) {
    output.textContent = `[Earlier output omitted.]\n${output.textContent.slice(-1_900_000)}`;
  }
  output.scrollTop = output.scrollHeight;
}

async function run(): Promise<void> {
  if (!hasSource || activeId) return;
  const id = crypto.randomUUID();
  activeId = id;
  receivedOutput = false;
  output.textContent = "";
  status.textContent = "Running...";
  status.classList.remove("error");
  openButton.disabled = true;
  runButton.disabled = true;
  stopButton.disabled = false;
  try {
    const result = await window.launcher.run(id, emulate.checked);
    if (!receivedOutput) appendOutput(result.output || "Finished with no output.\n");
    status.textContent = result.exitCode === 0
      ? "Program finished successfully."
      : `Program exited with code ${result.exitCode}.`;
    status.classList.toggle("error", result.exitCode !== 0);
  } finally {
    activeId = null;
    openButton.disabled = false;
    runButton.disabled = !hasSource;
    stopButton.disabled = true;
  }
}

openButton.addEventListener("click", () => {
  void window.launcher.openFile().then((state) => {
    if (state) {
      showState(state);
      status.textContent = "Ready.";
      status.classList.remove("error");
      output.textContent = "";
    }
  }).catch(reportError);
});
runButton.addEventListener("click", () => void run().catch(reportError));
stopButton.addEventListener("click", () => {
  if (activeId) void window.launcher.stop(activeId).catch(reportError);
});
window.launcher.onProcessOutput((message: ProcessOutput) => {
  if (message.id !== activeId) return;
  receivedOutput = true;
  appendOutput(message.text);
});
void window.launcher.state().then((state) => {
  showState(state);
  emulate.checked = state.emulate;
  if (state.autoRun) return run();
}).catch(reportError);
