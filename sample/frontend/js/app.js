// ============================================================================
// TauriCPP 无边框示例：GoldenDict 主题 + 高速通信基准
// ============================================================================

const THEMES = {
    'cream-gold': {
        name: '米白金',
        colors: { bg:'#faf8f2', surface:'#fff', border:'#d4c9a8', primary:'#b8943a', primaryHover:'#a08030',
            primaryGradient:'#7a6220', primaryRgb:'184,148,58', secondary:'#f0ead6', text:'#3a3530',
            textSecondary:'#8a7a4a', textMuted:'#a09888', inputBg:'#fff', headerBg:'#f0ead6' }
    },
    'ink-wash': {
        name: '墨韵',
        colors: { bg:'#f5f3ef', surface:'#fff', border:'#c4b99a', primary:'#5a5a5a', primaryHover:'#4a4a4a',
            primaryGradient:'#2a2a2a', primaryRgb:'90,90,90', secondary:'#eae6de', text:'#2a2825',
            textSecondary:'#6a5a4a', textMuted:'#9a9085', inputBg:'#fff', headerBg:'#eae6de' }
    },
    'sage': {
        name: '鼠尾草',
        colors: { bg:'#f4f7f4', surface:'#fff', border:'#a8bda8', primary:'#6a8a6a', primaryHover:'#5a7a5a',
            primaryGradient:'#3a5a3a', primaryRgb:'106,138,106', secondary:'#e0ede0', text:'#2a352a',
            textSecondary:'#5a7a5a', textMuted:'#8aa08a', inputBg:'#fff', headerBg:'#e0ede0' }
    },
    'dusty-rose': {
        name: '枯玫瑰',
        colors: { bg:'#faf5f5', surface:'#fff', border:'#d4b0b0', primary:'#b87a7a', primaryHover:'#a86a6a',
            primaryGradient:'#8a4a4a', primaryRgb:'184,122,122', secondary:'#f0e4e4', text:'#3a2a2a',
            textSecondary:'#a06a6a', textMuted:'#b09090', inputBg:'#fff', headerBg:'#f0e4e4' }
    },
    'indigo': {
        name: '靛蓝',
        colors: { bg:'#f5f6fa', surface:'#fff', border:'#a8b4d4', primary:'#5a7aaa', primaryHover:'#4a6a9a',
            primaryGradient:'#3a5a7a', primaryRgb:'90,122,170', secondary:'#e0e6f0', text:'#2a2a3a',
            textSecondary:'#4a6a8a', textMuted:'#8a98aa', inputBg:'#fff', headerBg:'#e0e6f0' }
    },
    'slate': {
        name: '石板',
        colors: { bg:'#f4f5f6', surface:'#fff', border:'#b0b4b8', primary:'#6a7a8a', primaryHover:'#5a6a7a',
            primaryGradient:'#3a4a5a', primaryRgb:'106,122,138', secondary:'#e0e4e6', text:'#2a3035',
            textSecondary:'#5a6a7a', textMuted:'#8a96a0', inputBg:'#fff', headerBg:'#e0e4e6' }
    }
};

const THEME_KEY = 'tauricpp.frameless.theme';

function applyTheme(name) {
    const theme = THEMES[name];
    if (!theme) return;
    const root = document.documentElement;
    const vars = {
        '--bg': theme.colors.bg, '--surface': theme.colors.surface, '--border': theme.colors.border,
        '--primary': theme.colors.primary, '--primary-hover': theme.colors.primaryHover,
        '--primary-gradient': theme.colors.primaryGradient, '--primary-rgb': theme.colors.primaryRgb,
        '--secondary': theme.colors.secondary, '--text': theme.colors.text,
        '--text-secondary': theme.colors.textSecondary, '--text-muted': theme.colors.textMuted,
        '--input-bg': theme.colors.inputBg, '--header-bg': theme.colors.headerBg
    };
    Object.keys(vars).forEach(k => root.style.setProperty(k, vars[k]));
    document.querySelectorAll('.theme-option').forEach(el => {
        el.classList.toggle('active', el.dataset.theme === name);
    });
    try { localStorage.setItem(THEME_KEY, name); } catch (e) { /* 忽略 */ }
}

(function initThemePicker() {
    const picker = document.getElementById('themePicker');
    if (!picker) return;
    Object.keys(THEMES).forEach(name => {
        const t = THEMES[name];
        const el = document.createElement('div');
        el.className = 'theme-option';
        el.dataset.theme = name;
        el.title = t.name;
        el.style.background = t.colors.bg;
        el.style.borderColor = t.colors.border;
        const dot = document.createElement('span');
        dot.className = 'theme-dot';
        dot.style.background = 'linear-gradient(135deg,' + t.colors.primary + ',' + t.colors.primaryGradient + ')';
        el.appendChild(dot);
        el.addEventListener('click', () => applyTheme(name));
        picker.appendChild(el);
    });
    let saved = 'cream-gold';
    try { saved = localStorage.getItem(THEME_KEY) || saved; } catch (e) { /* 忽略 */ }
    applyTheme(saved);
})();

// ---------------------------------------------------------------------------
// 窗口控制（无边框专有）
// ---------------------------------------------------------------------------
const invoke = (cmd, args) => {
    if (typeof __tauricpp__ === 'undefined') return Promise.resolve({});
    return __tauricpp__.invoke(cmd, args || {});
};

(function initWindowChrome() {
    const titlebar = document.getElementById('titlebar');
    const btnMaximize = document.getElementById('btnMaximize');
    if (!titlebar || !btnMaximize) return;

    function setMaximizeIcon(maximized) {
        btnMaximize.classList.toggle('is-maximized', !!maximized);
        document.documentElement.classList.toggle('is-maximized', !!maximized);
        const label = maximized ? '向下还原' : '最大化';
        btnMaximize.title = label;
        btnMaximize.setAttribute('aria-label', label);
    }
    async function syncMaximizeIcon() {
        try {
            const r = await invoke('window.is_maximized');
            if (r && typeof r.maximized === 'boolean') setMaximizeIcon(r.maximized);
        } catch (e) { /* 忽略 */ }
    }

    document.getElementById('btnMinimize').addEventListener('click', () => invoke('window.minimize'));
    btnMaximize.addEventListener('click', async () => {
        try {
            const r = await invoke('window.toggle_maximize');
            setMaximizeIcon(r && r.maximized);
        } catch (e) { syncMaximizeIcon(); }
    });
    document.getElementById('btnClose').addEventListener('click', () => invoke('window.close'));

    // 拖动阈值 3px：不移动时才能正常派发 dblclick
    titlebar.addEventListener('mousedown', function (e) {
        if (e.button !== 0 || e.target.closest('.window-controls')) return;
        const sx = e.clientX, sy = e.clientY;
        let dragging = false;
        const cleanup = () => {
            document.removeEventListener('mousemove', onMove);
            document.removeEventListener('mouseup', onUp);
        };
        const onMove = ev => {
            if (dragging) return;
            if (Math.abs(ev.clientX - sx) > 3 || Math.abs(ev.clientY - sy) > 3) {
                dragging = true; cleanup(); invoke('window.start_drag');
            }
        };
        const onUp = () => cleanup();
        document.addEventListener('mousemove', onMove);
        document.addEventListener('mouseup', onUp);
    });
    titlebar.addEventListener('dblclick', function (e) {
        if (e.target.closest('.window-controls')) return;
        btnMaximize.click();
    });

    // 边缘缩放命中区
    document.querySelectorAll('.resize-edge').forEach(edge => {
        edge.addEventListener('pointerdown', function (e) {
            if (e.button !== 0) return;
            e.preventDefault(); e.stopPropagation();
            invoke('window.start_resize', { direction: edge.dataset.dir });
        });
    });

    let timer = null;
    window.addEventListener('resize', () => {
        clearTimeout(timer);
        timer = setTimeout(syncMaximizeIcon, 120);
    });
    syncMaximizeIcon();
})();

// ---------------------------------------------------------------------------
// 高速通信基准
// ---------------------------------------------------------------------------
const benchLog = document.getElementById('benchLog');
const btnIds = ['btnSeq', 'btnConcurrent', 'btnPayload', 'btnEvents'];

function logLine(html) {
    if (!benchLog) return;
    const now = new Date();
    const ts = [now.getHours(), now.getMinutes(), now.getSeconds()]
        .map(v => String(v).padStart(2, '0')).join(':');
    const div = document.createElement('div');
    div.innerHTML = '<span class="t">[' + ts + ']</span> ' + html;
    benchLog.appendChild(div);
    benchLog.scrollTop = benchLog.scrollHeight;
}

function getCount() {
    const el = document.getElementById('benchCount');
    let n = parseInt(el ? el.value : '1000', 10);
    if (!Number.isFinite(n)) n = 1000;
    return Math.max(10, Math.min(20000, n));
}

function setBusy(busy) {
    btnIds.forEach(id => {
        const el = document.getElementById(id);
        if (el) el.disabled = busy;
    });
}

function report(ms, ops, bandwidthMB, events) {
    const sec = ms / 1000;
    const set = (id, value) => { const el = document.getElementById(id); if (el) el.textContent = value; };
    set('statOps', sec > 0 ? Math.round(ops / sec).toLocaleString() : '—');
    set('statLatency', ops > 0 ? (ms / ops).toFixed(3) : '—');
    set('statBandwidth', bandwidthMB != null && sec > 0 ? (bandwidthMB / sec).toFixed(2) : '—');
    set('statEvents', events != null ? events.toLocaleString() : '—');
}

async function benchSequential() {
    const n = getCount();
    setBusy(true);
    logLine('顺序往返 ' + n + ' 次，开始…');
    const t0 = performance.now();
    for (let i = 0; i < n; i++) {
        const r = await invoke('perf.ping', { seq: i });
        if (r && r.error) { logLine('错误：' + r.error); setBusy(false); return; }
    }
    const ms = performance.now() - t0;
    report(ms, n);
    logLine('<span class="ok">完成</span> 顺序 ' + n + ' 次 / ' + ms.toFixed(1) + ' ms');
    setBusy(false);
}

async function benchConcurrent() {
    const n = getCount();
    setBusy(true);
    logLine('并发突发 ' + n + ' 次，开始…');
    const jobs = [];
    for (let i = 0; i < n; i++) jobs.push(invoke('perf.ping', { seq: i }));
    const t0 = performance.now();
    await Promise.all(jobs);
    const ms = performance.now() - t0;
    report(ms, n);
    logLine('<span class="ok">完成</span> 并发 ' + n + ' 次 / ' + ms.toFixed(1) + ' ms');
    setBusy(false);
}

async function benchPayload() {
    const n = 8;
    const bytes = 512 * 1024;
    const payload = 'x'.repeat(bytes);
    setBusy(true);
    logLine('大包上行 ' + (bytes / 1024) + ' KB × ' + n + '，开始…');
    const t0 = performance.now();
    for (let i = 0; i < n; i++) {
        const r = await invoke('perf.ping', { seq: i, payload: payload });
        if (r && r.error) { logLine('错误：' + r.error); setBusy(false); return; }
    }
    const ms = performance.now() - t0;
    const totalMB = bytes * n / (1024 * 1024);
    report(ms, n, totalMB);
    logLine('<span class="ok">完成</span> ' + totalMB.toFixed(2) + ' MB / ' + ms.toFixed(1) + ' ms');
    setBusy(false);
}

async function benchEvents() {
    const n = getCount();
    setBusy(true);
    logLine('C++ → JS 事件流 ' + n + ' 条，开始…');
    let received = 0;
    const unlisten = __tauricpp__.listen('perf.tick', () => { received++; });
    const t0 = performance.now();
    const r = await invoke('perf.emit', { count: n });
    // 事件由 C++ 以 ExecuteScript 方式投递，可能晚于 invoke 的响应
    const deadline = performance.now() + 5000;
    while (received < n && performance.now() < deadline) {
        await new Promise(resolve => setTimeout(resolve, 10));
    }
    const ms = performance.now() - t0;
    unlisten();
    report(ms, Math.max(received, 1), null, received);
    logLine('<span class="ok">完成</span> 收到 ' + received + ' / ' + (r && r.emitted || n)
        + ' 条事件 / ' + ms.toFixed(1) + ' ms');
    setBusy(false);
}

document.getElementById('btnSeq')?.addEventListener('click', benchSequential);
document.getElementById('btnConcurrent')?.addEventListener('click', benchConcurrent);
document.getElementById('btnPayload')?.addEventListener('click', benchPayload);
document.getElementById('btnEvents')?.addEventListener('click', benchEvents);
document.getElementById('btnClear')?.addEventListener('click', () => { if (benchLog) benchLog.innerHTML = ''; });

document.getElementById('btnEcho')?.addEventListener('click', async () => {
    const input = document.getElementById('echoInput');
    const out = document.getElementById('echoLog');
    const r = await invoke('echo', { message: input ? input.value : '' });
    if (out) out.textContent = JSON.stringify(r, null, 2);
});
