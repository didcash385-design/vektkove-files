'use strict';

const $ = id => document.getElementById(id);
const editor = $('editor');
const openButton = $('open-button');
const saveButton = $('save-button');
const saveAsButton = $('save-as-button');
let current = null;
let savedText = '';
let dirty = false;
let busy = false;
let dragDepth = 0;
let renderScheduled = false;
let toastTimer;

const mac = navigator.platform.toLowerCase().includes('mac');
$('open-shortcut').textContent = mac ? '⌘ O' : 'Ctrl O';
$('save-shortcut').textContent = mac ? '⌘ S' : 'Ctrl S';

function showError(error) {
  const message = String(error?.message || error).replace(/^Error invoking remote method '[^']+': Error: /, '');
  $('toast').textContent = message;
  $('toast').hidden = false;
  $('status').textContent = 'Something needs your attention';
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => { $('toast').hidden = true; }, 8000);
}

function setBusy(value) {
  busy = value;
  editor.readOnly = value || !current?.editable;
  openButton.disabled = value;
  $('welcome-open').disabled = value;
  saveButton.disabled = value || !current?.editable || !dirty;
  saveAsButton.disabled = value || !current?.editable;
}

function updateDirty() {
  dirty = !!current?.editable && editor.value !== savedText;
  $('dirty-dot').hidden = !dirty;
  saveButton.disabled = busy || !dirty;
  $('status').textContent = dirty ? 'Unsaved changes' : current ? 'All changes saved' : 'Ready when you are';
  document.title = `${dirty ? '● ' : ''}${current ? `${current.name} — ` : ''}Vektkove File Studio`;
}

function updateLines() {
  renderScheduled = false;
  let lines = 1;
  let position = -1;
  while ((position = editor.value.indexOf('\n', position + 1)) !== -1) lines++;
  $('detail-lines').textContent = current ? lines.toLocaleString() : '—';
  $('line-numbers').textContent = lines <= 4000 ? Array.from({ length: lines }, (_, index) => index + 1).join('\n') : '⋮';
}

function scheduleLines() {
  if (!renderScheduled) {
    renderScheduled = true;
    requestAnimationFrame(updateLines);
  }
}

function formatSize(bytes) {
  if (bytes < 1024) return `${bytes} B`;
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(1)} KB`;
  return `${(bytes / (1024 * 1024)).toFixed(1)} MB`;
}

function showDocument(file) {
  current = file;
  editor.value = file.text;
  editor.readOnly = !file.editable;
  savedText = editor.value;
  $('welcome').hidden = true;
  $('editor-view').hidden = false;
  $('tab-name').textContent = file.name;
  $('breadcrumb').textContent = file.name;
  $('sidebar-file').classList.remove('empty');
  $('sidebar-file').textContent = file.name;
  $('file-path').textContent = file.path;
  $('file-type').textContent = file.extension.slice(1).toUpperCase();
  $('tab-glyph').textContent = file.editable ? '{ }' : '0x';
  $('read-mode').textContent = file.editable ? 'EDITOR' : 'READ ONLY';
  $('detail-type').textContent = file.extension.slice(1).toUpperCase();
  $('detail-size').textContent = formatSize(file.size);
  $('detail-encoding').textContent = file.editable ? `UTF-8${file.bom ? ' + BOM' : ''}` : 'Read-only';
  $('status-mode').textContent = file.editable ? 'UTF-8 · LOCAL' : 'READ ONLY · LOCAL';
  $('notice').hidden = !file.reason;
  $('notice').textContent = file.reason ? `${file.reason}${file.previewTruncated ? ' Showing the first 64 KiB.' : ''}` : '';
  updateDirty();
  updateLines();
  setBusy(false);
  editor.focus();
}

function mayReplace() {
  return !dirty || window.confirm('Discard your unsaved changes?');
}

async function openFile(file) {
  if (busy || !mayReplace()) return;
  setBusy(true);
  try {
    const result = file ? await window.studio.drop(file) : await window.studio.open();
    if (result) showDocument(result);
  } catch (error) {
    showError(error);
  } finally {
    setBusy(false);
  }
}

async function saveFile(saveAs = false) {
  if (busy || !current?.editable || (!saveAs && !dirty)) return;
  setBusy(true);
  try {
    const result = await window.studio.save(editor.value, saveAs);
    if (result) showDocument(result);
  } catch (error) {
    showError(error);
  } finally {
    setBusy(false);
  }
}

openButton.addEventListener('click', () => openFile());
$('welcome-open').addEventListener('click', () => openFile());
saveButton.addEventListener('click', () => saveFile());
saveAsButton.addEventListener('click', () => saveFile(true));
editor.addEventListener('input', () => { updateDirty(); scheduleLines(); });
editor.addEventListener('scroll', () => { $('line-numbers').scrollTop = editor.scrollTop; });
editor.addEventListener('keydown', event => {
  if (event.key === 'Tab' && !event.shiftKey && !editor.readOnly) {
    event.preventDefault();
    editor.setRangeText('  ', editor.selectionStart, editor.selectionEnd, 'end');
    editor.dispatchEvent(new Event('input'));
  }
});
window.addEventListener('keydown', event => {
  if (!(mac ? event.metaKey : event.ctrlKey) || event.altKey) return;
  if (event.key.toLowerCase() === 'o') { event.preventDefault(); openFile(); }
  if (event.key.toLowerCase() === 's') { event.preventDefault(); saveFile(event.shiftKey); }
});
window.addEventListener('beforeunload', event => {
  if (dirty || busy) { event.preventDefault(); event.returnValue = false; }
});
window.addEventListener('dragenter', event => {
  event.preventDefault();
  if (event.dataTransfer.types.includes('Files')) {
    dragDepth++;
    $('drop-overlay').hidden = false;
  }
});
window.addEventListener('dragover', event => event.preventDefault());
window.addEventListener('dragleave', event => {
  event.preventDefault();
  dragDepth = Math.max(0, dragDepth - 1);
  if (!dragDepth) $('drop-overlay').hidden = true;
});
window.addEventListener('drop', event => {
  event.preventDefault();
  dragDepth = 0;
  $('drop-overlay').hidden = true;
  if (event.dataTransfer.files.length !== 1) {
    showError('Drop exactly one supported file.');
    return;
  }
  openFile(event.dataTransfer.files[0]);
});
