// TauriCPP 基础示例：双向通信 + 文件选择 + IndexedDB 持久化（默认主题，无额外 UI 框架）

// ---------- JS -> C++ ----------
const out = id => document.getElementById(id);

async function callGreet() {
    try {
        const r = await __tauricpp__.invoke('greet', { name: out('nameInput').value });
        out('result').textContent = 'greet → ' + JSON.stringify(r);
    } catch (e) { out('result').textContent = 'Error: ' + e.message; }
}

async function callAdd() {
    try {
        const r = await __tauricpp__.invoke('add', {
            a: parseInt(out('aInput').value, 10), b: parseInt(out('bInput').value, 10)
        });
        out('result').textContent = 'add → ' + JSON.stringify(r);
    } catch (e) { out('result').textContent = 'Error: ' + e.message; }
}

async function callEcho() {
    try {
        const r = await __tauricpp__.invoke('echo', { message: out('echoInput').value });
        out('result').textContent = 'echo → ' + JSON.stringify(r);
    } catch (e) { out('result').textContent = 'Error: ' + e.message; }
}

// ---------- C++ -> JS ----------
__tauricpp__.listen('timer', function (data) {
    const box = out('events');
    if (box.textContent === '等待事件…') box.textContent = '';
    const line = document.createElement('div');
    line.innerHTML = '<span class="time">[' + new Date().toLocaleTimeString() + ']</span> '
        + '<span class="data">' + JSON.stringify(data) + '</span>';
    box.appendChild(line);
    box.scrollTop = box.scrollHeight;
});

// ---------- 文件选择 ----------
async function openFile() {
    try {
        const r = await __tauricpp__.invoke('dialog.open', {
            title: 'Open File',
            filters: [
                { name: 'Text Files', pattern: '*.txt' },
                { name: 'All Files', pattern: '*.*' }
            ]
        });
        out('dialogResult').textContent = JSON.stringify(r, null, 2);
    } catch (e) { out('dialogResult').textContent = 'Error: ' + e.message; }
}

async function pickFolder() {
    try {
        const r = await __tauricpp__.invoke('dialog.pick_folder', { title: 'Select Folder' });
        out('dialogResult').textContent = JSON.stringify(r, null, 2);
    } catch (e) { out('dialogResult').textContent = 'Error: ' + e.message; }
}

// ---------- IndexedDB ----------
const DB_NAME = 'tauricpp_config';
const STORE = 'kv';

function openDB() {
    return new Promise((resolve, reject) => {
        const req = indexedDB.open(DB_NAME, 1);
        req.onupgradeneeded = e => {
            const db = e.target.result;
            if (!db.objectStoreNames.contains(STORE)) db.createObjectStore(STORE);
        };
        req.onsuccess = e => resolve(e.target.result);
        req.onerror = e => reject(e.target.error);
    });
}

function showConfig(msg) {
    out('configResult').textContent = typeof msg === 'string' ? msg : JSON.stringify(msg, null, 2);
}

async function configSave() {
    const key = out('configKey').value.trim();
    if (!key) { showConfig('Error: key is empty'); return; }
    try {
        const db = await openDB();
        const tx = db.transaction(STORE, 'readwrite');
        tx.objectStore(STORE).put(out('configValue').value, key);
        await new Promise((res, rej) => { tx.oncomplete = res; tx.onerror = rej; });
        showConfig('Saved: ' + key);
    } catch (e) { showConfig('Error: ' + e.message); }
}

async function configLoad() {
    const key = out('configKey').value.trim();
    if (!key) { showConfig('Error: key is empty'); return; }
    try {
        const db = await openDB();
        const tx = db.transaction(STORE, 'readonly');
        const req = tx.objectStore(STORE).get(key);
        const value = await new Promise((res, rej) => {
            req.onsuccess = () => res(req.result); req.onerror = rej;
        });
        if (value !== undefined) out('configValue').value = value;
        showConfig(value !== undefined ? 'Loaded: ' + JSON.stringify({ [key]: value }) : 'Key not found: ' + key);
    } catch (e) { showConfig('Error: ' + e.message); }
}

async function configLoadAll() {
    try {
        const db = await openDB();
        const tx = db.transaction(STORE, 'readonly');
        const store = tx.objectStore(STORE);
        const [values, keys] = await Promise.all([
            new Promise((res, rej) => { const r = store.getAll(); r.onsuccess = () => res(r.result); r.onerror = rej; }),
            new Promise((res, rej) => { const r = store.getAllKeys(); r.onsuccess = () => res(r.result); r.onerror = rej; })
        ]);
        const obj = {};
        keys.forEach((k, i) => { obj[k] = values[i]; });
        showConfig('All config (' + keys.length + '):\n' + JSON.stringify(obj, null, 2));
    } catch (e) { showConfig('Error: ' + e.message); }
}

async function configDelete() {
    const key = out('configKey').value.trim();
    if (!key) { showConfig('Error: key is empty'); return; }
    try {
        const db = await openDB();
        const tx = db.transaction(STORE, 'readwrite');
        tx.objectStore(STORE).delete(key);
        await new Promise((res, rej) => { tx.oncomplete = res; tx.onerror = rej; });
        showConfig('Deleted key: ' + key);
    } catch (e) { showConfig('Error: ' + e.message); }
}

async function configClear() {
    try {
        const db = await openDB();
        const tx = db.transaction(STORE, 'readwrite');
        tx.objectStore(STORE).clear();
        await new Promise((res, rej) => { tx.oncomplete = res; tx.onerror = rej; });
        showConfig('All config cleared.');
    } catch (e) { showConfig('Error: ' + e.message); }
}

out('btnGreet').addEventListener('click', callGreet);
out('btnAdd').addEventListener('click', callAdd);
out('btnEcho').addEventListener('click', callEcho);
out('btnOpenFile').addEventListener('click', openFile);
out('btnPickFolder').addEventListener('click', pickFolder);
out('btnSave').addEventListener('click', configSave);
out('btnLoad').addEventListener('click', configLoad);
out('btnLoadAll').addEventListener('click', configLoadAll);
out('btnDelete').addEventListener('click', configDelete);
out('btnClear').addEventListener('click', configClear);
