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
// Both clients run serially. Share the WebAssembly heap instead of
// instantiating Graphviz for every dot fence.
let viz;
function graphviz() {
    return viz ??= Viz.instance().catch(error => { viz = undefined; throw error; });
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
        const engine = await graphviz();
        return engine.renderString(text, {format: 'svg'});
    }
    globalThis.PLANTUML_VIZ ??= {instance:graphviz};
    const plant = await import('/plantuml.js');
    const lines = text.replace(/\r/g, '').trim().split('\n');
    if (!/^@start/i.test(lines[0])) {
        lines.unshift('@startuml');
        lines.push('@enduml');
    }
    return new Promise((resolve, reject) => plant.renderToString(lines, resolve, reject, {maxSvgSize:4096}));
}

function parse(svg) {
    if (typeof svg !== 'string' || svg.length > 3000000) throw Error('SVG');
    const root = new DOMParser().parseFromString(svg, 'image/svg+xml').documentElement;
    if (root.localName !== 'svg') throw Error('Parse');
    const box = root.viewBox.baseVal;
    const w = box.width || parseFloat(root.getAttribute('width'));
    const h = box.height || parseFloat(root.getAttribute('height'));
    if (!(w > 0 && h > 0 && w <= 16000 && h <= 16000)) throw Error('Bounds');
    root.style.removeProperty('max-width');
    if (!box.width) root.setAttribute('viewBox', '0 0 '+w+' '+h);
    return {root,w,h};
}
async function image({root,w,h}) {
    root.setAttribute('width',w);
    root.setAttribute('height',h);
    const img = new Image();
    img.src = 'data:image/svg+xml;charset=utf-8,' +
        encodeURIComponent(new XMLSerializer().serializeToString(root));
    await img.decode();
    return img;
}
async function raster(svg) {
    const {root,w,h} = parse(svg);
    const scale = Math.min(1.25, 1200/w, 1500/h, Math.sqrt(480000/(w*h)));
    const canvas = document.createElement('canvas');
    canvas.width = Math.max(1, Math.floor(w*scale));
    canvas.height = Math.max(1, Math.floor(h*scale));
    const img = await image({root,w:canvas.width,h:canvas.height});
    const ctx = canvas.getContext('2d');
    ctx.fillStyle = '#ffffff';
    ctx.fillRect(0,0,canvas.width,canvas.height);
    ctx.drawImage(img,0,0);
    const png = canvas.toDataURL('image/png').split(',')[1];
    canvas.width = canvas.height = 0;
    return png;
}
chrome.webview.addEventListener('message', async event => {
    try {
        const data = event.data;
        send(await raster(await render(data[0], data.slice(1))));
    } catch (error) {
        send('!error');
    }
});
// SVG remains an isolated image. Do not insert diagram markup in the
// page or use the preview's low-resolution canvas for printing.
window.addEventListener('load', async () => {
    if (!document.body?.hasAttribute('data-print')) return send('ready');
    try {
        let fallback = false;
        // Reference decoded images already on this page, without retaining
        // another copy of the SVG. Bound the keys even for long, unique input.
        const images = new Map();
        for (const block of document.querySelectorAll('pre[data-diagram]')) {
            try {
                const kind = block.dataset.diagram, source = block.textContent;
                const key = source.length <= 4096 ? kind + source : null;
                if (key && images.has(key)) {
                    block.replaceWith(images.get(key).cloneNode(false));
                    continue;
                }
                const svg = await render(kind, source);
                const vector = parse(svg);
                // A CSS shadow filter can flatten each node to a bitmap in
                // Chromium's PDF output. Keep outlines, fills and text native.
                const style = vector.root.ownerDocument.createElementNS(vector.root.namespaceURI, 'style');
                style.textContent = '*{filter:none!important}';
                vector.root.appendChild(style);
                const img = await image(vector);
                img.style.width = Math.min(1200, vector.w * 1.25) + 'px';
                img.className = 'diagram';
                block.replaceWith(img);
                if (key && images.size < 32) images.set(key, img);
            } catch {
                fallback = true;
            }
        }
        for (const img of document.querySelectorAll('img:not(.diagram)')) {
            if (!img.complete || !img.naturalWidth) fallback = true;
        }
        document.body.getBoundingClientRect();
        await document.fonts.ready;
        // Keep short blocks with their headings. Oversized blocks must be
        // allowed to use the remaining space instead of forcing a page break.
        const height = parseFloat(getComputedStyle(document.documentElement).getPropertyValue('--print-height'));
        const split = [];
        for (const el of document.querySelectorAll('pre,table,tr')) {
            const title = el.previousElementSibling;
            const lead = title?.matches('h1,h2,h3,h4,h5,h6') ? title.offsetHeight + 24 : 0;
            if (el.offsetHeight + lead >= height - 4) split.push(el);
        }
        for (const el of split) el.classList.add('split');
        send(fallback ? 'fallback' : 'ready');
    } catch { send('!error'); }
});
)JS";
}
