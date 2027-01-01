#pragma once

// Fixed virtual resources. Diagram input only travels through the message API.
namespace diagrams {
constexpr char hostPage[] = R"HTML(<!doctype html><meta charset="utf-8">
<script src="/bridge.js"></script>)HTML";

constexpr char bridge[] = R"JS(
"use strict";
const send = value => chrome.webview.postMessage(value);
const loaded = new Map();
function load(url) {
    if (!loaded.has(url)) loaded.set(url, new Promise((resolve, reject) => {
        const el = document.createElement("script");
        el.src = url;
        el.onload = resolve;
        el.onerror = reject;
        document.head.append(el);
    }));
    return loaded.get(url);
}
async function render(kind, text) {
    if (kind === 'm') {
        await load('/mermaid.min.js');
        mermaid.initialize({ startOnLoad: false, securityLevel: 'strict', maxEdges: 500,
            suppressErrorRendering: true, htmlLabels: false, flowchart: {htmlLabels: false},
            theme: 'default', fontFamily: 'Segoe UI,Microsoft YaHei,sans-serif' });
        return (await mermaid.render('diagram', text)).svg;
    }
    await load('/viz-global.js');
    if (kind === 'd') {
        const engine = await Viz.instance();
        return engine.renderString(text, {format: 'svg'});
    }
    const plant = await import('/plantuml.js');
    const lines = text.replace(/\r/g, '').trim().split('\n');
    if (!/^@start/i.test(lines[0])) {
        lines.unshift('@startuml');
        lines.push('@enduml');
    }
    return new Promise((resolve, reject) => plant.renderToString(lines, resolve, reject, {maxSvgSize:4096}));
}

async function raster(svg) {
    if (typeof svg !== 'string' || svg.length > 3000000) throw Error('SVG');
    const root = new DOMParser().parseFromString(svg, 'image/svg+xml').documentElement;
    if (root.localName !== 'svg') throw Error('Parse');
    const box = root.viewBox.baseVal;
    const w = box.width || parseFloat(root.getAttribute('width'));
    const h = box.height || parseFloat(root.getAttribute('height'));
    if (!(w > 0 && h > 0 && w <= 16000 && h <= 16000)) throw Error('Bounds');
    const scale = Math.min(1.25, 1200/w, 1500/h, Math.sqrt(480000/(w*h)));
    const canvas = document.createElement('canvas');
    canvas.width = Math.max(1, Math.floor(w*scale));
    canvas.height = Math.max(1, Math.floor(h*scale));
    root.style.removeProperty('max-width');
    root.setAttribute('width', canvas.width);
    root.setAttribute('height', canvas.height);
    if (!box.width) root.setAttribute('viewBox', '0 0 '+w+' '+h);
    // Only decode as an image. Never insert the SVG into the active page.
    const img = new Image();
    img.src = 'data:image/svg+xml;charset=utf-8,' +
        encodeURIComponent(new XMLSerializer().serializeToString(root));
    await img.decode();
    const ctx = canvas.getContext('2d');
    ctx.fillStyle = '#ffffff';
    ctx.fillRect(0,0,canvas.width,canvas.height);
    ctx.drawImage(img,0,0);
    return canvas.toDataURL('image/png').split(',')[1];
}
chrome.webview.addEventListener('message', async event => {
    try {
        const data = event.data;
        send(await raster(await render(data[0], data.slice(1))));
    } catch (error) {
        send('!error');
    }
});
window.addEventListener('load', () => send('ready'));
)JS";
}
