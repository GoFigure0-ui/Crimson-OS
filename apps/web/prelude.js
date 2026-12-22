// prelude.js — the web's API for page scripts, in Crimson OS's Browser
// (Edition 8 V8). Runs in each page's world before the page's own scripts,
// on top of the small core in js.c (__document, __NodeProto, __setTimer,
// __fetch, ...). Built into the Browser by tools/mkprelude.py.
(function () {
'use strict';
var G = globalThis, P = __NodeProto, doc = __document;
G.window = G; G.self = G; G.top = G; G.parent = G; G.frames = G;
G.document = doc;

// ---------- Console ----------
function show(a) {
    var out = [];
    for (var i = 0; i < a.length; i++) {
        var v = a[i];
        if (typeof v === 'string') out.push(v);
        else { try { out.push(v instanceof Error ? String(v) + (v.stack ? '\n' + v.stack : '') : JSON.stringify(v)); } catch (e) { out.push(String(v)); } }
    }
    return out.join(' ');
}
G.console = {
    log: function () { __log(0, show(arguments)); }, info: function () { __log(0, show(arguments)); },
    debug: function () {}, trace: function () {}, group: function () {}, groupEnd: function () {}, groupCollapsed: function () {},
    time: function () {}, timeEnd: function () {}, table: function () {}, dir: function () {},
    warn: function () { __log(1, show(arguments)); }, error: function () { __log(2, show(arguments)); },
    assert: function (c) { if (!c) __log(2, 'assertion failed'); }
};

// ---------- Timers ----------
G.setTimeout = function (f, ms) { return __setTimer(f, ms | 0, 0, Array.prototype.slice.call(arguments, 2)); };
G.setInterval = function (f, ms) { return __setTimer(f, ms | 0, 1, Array.prototype.slice.call(arguments, 2)); };
G.clearTimeout = G.clearInterval = function (id) { if (id) __clearTimer(id); };
G.requestAnimationFrame = function (f) { return __setTimer(function () { f(__now()); }, 16, 0, []); };
G.cancelAnimationFrame = G.clearTimeout;
G.requestIdleCallback = function (f) { return __setTimer(function () { f({ didTimeout: false, timeRemaining: function () { return 10; } }); }, 50, 0, []); };
G.cancelIdleCallback = G.clearTimeout;
G.queueMicrotask = function (f) { Promise.resolve().then(f); };
// (Ed10 V8.1) Marks and measures are kept (the last 1000), and can be cleared.
G.performance = (function () {
    var list = [];
    function add(type, name, at, len, detail) {
        var e = { name: String(name), entryType: type, startTime: at, duration: len, detail: detail === undefined ? null : detail };
        e.toJSON = function () { return { name: e.name, entryType: type, startTime: at, duration: len, detail: e.detail }; };
        list.push(e);
        if (list.length > 1000) list.shift();
        return e;
    }
    function when(x, other) {                      // a time, or the last mark of that name
        if (x === undefined || x === null) return other;
        if (typeof x === 'number') return x;
        for (var i = list.length - 1; i >= 0; i--) if (list[i].entryType === 'mark' && list[i].name === String(x)) return list[i].startTime;
        return 0;
    }
    function clear(type) { return function (name) { list = list.filter(function (e) { return e.entryType !== type || (name !== undefined && e.name !== String(name)); }); }; }
    function find(f) { return list.filter(f).sort(function (a, b) { return a.startTime - b.startTime; }); }
    return {
        now: function () { return __now(); }, timing: {}, timeOrigin: Date.now() - __now(),
        mark: function (name, o) { return add('mark', name, when(o && o.startTime, __now()), 0, o ? o.detail : null); },
        measure: function (name, from, to) {
            var o = from && typeof from === 'object' ? from : { start: from, end: to }, end = when(o.end, __now()), start = when(o.start, 0);
            if (o.duration !== undefined) { if (o.start === undefined) start = end - o.duration; else end = start + o.duration; }
            return add('measure', name, start, end - start, o.detail);
        },
        clearMarks: clear('mark'), clearMeasures: clear('measure'), clearResourceTimings: function () {},
        getEntries: function () { return find(function () { return true; }); },
        getEntriesByName: function (n, t) { return find(function (e) { return e.name === String(n) && (t === undefined || e.entryType === t); }); },
        getEntriesByType: function (t) { return find(function (e) { return e.entryType === t; }); }
    };
})();

// ---------- Events ----------
function Event(type, init) {
    init = init || {};
    this.type = String(type); this.bubbles = !!init.bubbles; this.cancelable = !!init.cancelable;
    this.defaultPrevented = false; this.target = null; this.currentTarget = null; this.timeStamp = __now();
    this.detail = init.detail; this._stop = false; this.isTrusted = false;
}
Event.prototype.preventDefault = function () { if (this.cancelable !== false) this.defaultPrevented = true; };
Event.prototype.stopPropagation = function () { this._stop = true; };
Event.prototype.stopImmediatePropagation = function () { this._stop = true; this._now = true; };
G.Event = Event;
G.CustomEvent = function (type, init) { Event.call(this, type, init); };
G.CustomEvent.prototype = Object.create(Event.prototype);
['MouseEvent', 'KeyboardEvent', 'InputEvent', 'FocusEvent', 'UIEvent', 'PointerEvent', 'SubmitEvent',
 /* (Ed10 V5) without PromiseRejectionEvent, core-js swaps the engine's Promise for its own, much slower one */
 'PromiseRejectionEvent', 'ErrorEvent', 'MessageEvent', 'HashChangeEvent', 'PopStateEvent', 'StorageEvent', 'AnimationEvent', 'TransitionEvent', 'WheelEvent'].forEach(function (n) {
    G[n] = function (type, init) { Event.call(this, type, init); if (init) for (var k in init) if (!(k in this)) this[k] = init[k]; };
    G[n].prototype = Object.create(Event.prototype);
});

var listeners = new WeakMap();
function add(target, type, fn, opts) {
    if (!fn) return;
    var m = listeners.get(target);
    if (!m) { m = {}; listeners.set(target, m); }
    (m[type] = m[type] || []).push({ fn: fn, once: !!(opts && opts.once) });
}
function remove(target, type, fn) {
    var m = listeners.get(target), l = m && m[type];
    if (l) for (var i = 0; i < l.length; i++) if (l[i].fn === fn) { l.splice(i, 1); break; }
}
function fire(target, ev) {
    ev.currentTarget = target;
    var m = listeners.get(target), l = m && m[ev.type];
    if (l) {
        l = l.slice();
        for (var i = 0; i < l.length; i++) {
            if (l[i].once) remove(target, ev.type, l[i].fn);
            try { if (typeof l[i].fn === 'function') l[i].fn.call(target, ev); else if (l[i].fn && l[i].fn.handleEvent) l[i].fn.handleEvent(ev); }
            catch (e) { console.error(String(e) + (e && e.stack ? '\n' + e.stack : '')); }
            if (ev._now) return;
        }
    }
    // onclick="..." and el.onclick = function
    var h = target['on' + ev.type];
    if (typeof h !== 'function' && target.getAttribute && target.nodeType === 1) {
        var code = target.getAttribute('on' + ev.type);
        if (code) { try { h = new Function('event', code); } catch (e) { console.error(String(e)); } }
    }
    if (typeof h === 'function') {
        try { if (h.call(target, ev) === false) ev.preventDefault(); } catch (e) { console.error(String(e)); }
    }
}
function dispatch(target, ev) {
    ev.target = target;
    var path = [], n = target;
    while (n) { path.push(n); n = n.nodeType === 9 ? null : n.parentNode; }
    if (target.nodeType && path[path.length - 1] === doc) path.push(G);
    for (var i = 0; i < path.length; i++) {
        fire(path[i], ev);
        if (ev._stop || (!ev.bubbles && i === 0)) break;
    }
    return !ev.defaultPrevented;
}
P.addEventListener = G.addEventListener = function (t, f, o) { add(this === undefined ? G : this, t, f, o); };
P.removeEventListener = G.removeEventListener = function (t, f) { remove(this === undefined ? G : this, t, f); };
P.dispatchEvent = G.dispatchEvent = function (ev) { return dispatch(this === undefined ? G : this, ev); };
// The Browser: something happened (a click, typing...). true = a script prevented it.
G.__dispatch = function (node, type) {
    var ev = new Event(type, { bubbles: type !== 'focus' && type !== 'blur', cancelable: true });
    ev.isTrusted = true; ev.button = 0; ev.which = 1;
    dispatch(node, ev);
    return ev.defaultPrevented;
};

// ---------- Nodes ----------
P.ELEMENT_NODE = 1; P.TEXT_NODE = 3; P.DOCUMENT_NODE = 9;
function kids(n) { var a = [], c = n.firstChild; while (c) { a.push(c); c = c.nextSibling; } return a; }
function defs(o, props) { for (var k in props) Object.defineProperty(o, k, { get: props[k], configurable: true }); }
defs(P, {
    childNodes: function () { return kids(this); },
    children: function () { return kids(this).filter(function (c) { return c.nodeType === 1; }); },
    firstElementChild: function () { var c = this.firstChild; while (c && c.nodeType !== 1) c = c.nextSibling; return c; },
    lastElementChild: function () { var c = this.lastChild; while (c && c.nodeType !== 1) c = c.previousSibling; return c; },
    nextElementSibling: function () { var c = this.nextSibling; while (c && c.nodeType !== 1) c = c.nextSibling; return c; },
    previousElementSibling: function () { var c = this.previousSibling; while (c && c.nodeType !== 1) c = c.previousSibling; return c; },
    childElementCount: function () { return this.children.length; },
    parentElement: function () { var p = this.parentNode; return p && p.nodeType === 1 ? p : null; },
    ownerDocument: function () { return doc; },
    isConnected: function () { var n = this; while (n && n !== doc) n = n.parentNode; return n === doc; },
    localName: function () { return this.nodeType === 1 ? this.tagName.toLowerCase() : null; },
    attributes: function () {                          /* (Ed10 V5: by number and by name, as a NamedNodeMap; jQuery 1 asks by name) */
        var el = this, list = this.__attrNames().map(function (k) { return { name: k, localName: k, value: el.getAttribute(k), nodeName: k, specified: true }; });
        list.forEach(function (a) { if (!(a.name in list)) list[a.name] = a; });
        list.getNamedItem = function (k) { return list[String(k).toLowerCase()] || null; };
        list.item = function (i) { return list[i] || null; };
        return list;
    },
    innerText: function () { return this.textContent; },
    offsetWidth: function () { return this.getBoundingClientRect().width; },
    offsetHeight: function () { return this.getBoundingClientRect().height; },
    clientWidth: function () { return this.getBoundingClientRect().width; },
    clientHeight: function () { return this.getBoundingClientRect().height; },
    offsetTop: function () { return this.getBoundingClientRect().top + __scroll(); },
    offsetLeft: function () { return this.getBoundingClientRect().left; },
    offsetParent: function () { return doc.body; },
    scrollHeight: function () { return this.getBoundingClientRect().height; },
    scrollWidth: function () { return this.getBoundingClientRect().width; },
    style: function () { return styleOf(this); },
    classList: function () { return classListOf(this); },
    dataset: function () { return datasetOf(this); },
    form: function () { return this.closest ? this.closest('form') : null; },
    options: function () { return this.querySelectorAll('option'); },
    selectedIndex: function () { var o = this.querySelectorAll('option'), v = this.value; for (var i = 0; i < o.length; i++) if ((o[i].getAttribute('value') || o[i].textContent) === v) return i; return -1; },
    elements: function () { return this.querySelectorAll('input,select,textarea,button'); }
});
Object.defineProperty(P, 'innerText', { get: function () { return this.textContent; }, set: function (v) { this.textContent = v; }, configurable: true });
function attrProp(name, attr) {
    Object.defineProperty(P, name, { get: function () { var v = this.getAttribute(attr); return v === null ? '' : v; },
        set: function (v) { this.setAttribute(attr, String(v)); }, configurable: true });
}
attrProp('id', 'id'); attrProp('className', 'class'); attrProp('title', 'title'); attrProp('name', 'name'); attrProp('type', 'type');
attrProp('alt', 'alt'); attrProp('rel', 'rel'); attrProp('target', 'target'); attrProp('placeholder', 'placeholder'); attrProp('lang', 'lang');
attrProp('htmlFor', 'for'); attrProp('action', 'action'); attrProp('method', 'method'); attrProp('role', 'role');
['href', 'src', 'action'].forEach(function (k) {
    Object.defineProperty(P, k, { get: function () { var v = this.getAttribute(k); return v === null ? '' : new URL(v, location.href).href; },
        set: function (v) { this.setAttribute(k, String(v)); }, configurable: true });
});
['hidden', 'disabled', 'required', 'readOnly', 'multiple', 'selected', 'async', 'defer'].forEach(function (k) {
    var a = k.toLowerCase();
    Object.defineProperty(P, k, { get: function () { return this.getAttribute(a) !== null; },
        set: function (v) { if (v) this.setAttribute(a, ''); else this.removeAttribute(a); }, configurable: true });
});
P.hasAttribute = function (k) { return this.getAttribute(k) !== null; };
P.toggleAttribute = function (k, force) { var on = force === undefined ? !this.hasAttribute(k) : !!force; if (on) this.setAttribute(k, ''); else this.removeAttribute(k); return on; };
P.hasChildNodes = function () { return !!this.firstChild; };
P.getElementsByTagName = function (t) { return this.querySelectorAll(t === '*' ? '*' : t); };
P.getElementsByClassName = function (c) { return this.querySelectorAll(String(c).trim().split(/\s+/).map(function (x) { return '.' + x; }).join('')); };
P.closest = function (s) { var n = this; while (n && n.nodeType === 1) { if (n.matches(s)) return n; n = n.parentNode; } return null; };
P.webkitMatchesSelector = P.msMatchesSelector = P.matches;
function toNodes(args) {
    var out = [];
    for (var i = 0; i < args.length; i++) out.push(typeof args[i] === 'string' ? doc.createTextNode(args[i]) : args[i]);
    return out;
}
P.append = function () { var s = this; toNodes(arguments).forEach(function (n) { s.appendChild(n); }); };
// (Ed10 V8.1) The first of n and what follows it that isn't itself being moved: a place that stays put.
function staying(n, moving) { while (n && moving.indexOf(n) >= 0) n = n.nextSibling; return n; }
P.prepend = function () { var s = this, a = toNodes(arguments), f = staying(this.firstChild, a); a.forEach(function (n) { s.insertBefore(n, f); }); };
P.remove = function () { if (this.parentNode) this.parentNode.removeChild(this); };
P.before = function () { var p = this.parentNode, a = toNodes(arguments), s = staying(this, a); if (p) a.forEach(function (n) { p.insertBefore(n, s); }); };
P.after = function () { var p = this.parentNode, a = toNodes(arguments), nx = staying(this.nextSibling, a); if (p) a.forEach(function (n) { p.insertBefore(n, nx); }); };
P.replaceWith = function () { var p = this.parentNode, a = toNodes(arguments); if (!p) return; this.before.apply(this, a); if (a.indexOf(this) < 0) p.removeChild(this); };
P.replaceChildren = function () { while (this.firstChild) this.removeChild(this.firstChild); this.append.apply(this, arguments); };
P.insertAdjacentHTML = function (where, html) {
    var t = doc.createElement('div'); t.innerHTML = html;
    var nodes = kids(t), s = this, p = this.parentNode;
    where = String(where).toLowerCase();
    nodes.forEach(function (n) {
        if (where === 'beforebegin') p && p.insertBefore(n, s);
        else if (where === 'afterbegin') s.insertBefore(n, s.firstChild);
        else if (where === 'beforeend') s.appendChild(n);
        else if (where === 'afterend') p && p.insertBefore(n, s.nextSibling);
    });
};
P.insertAdjacentElement = function (where, el) { var h = el; this.insertAdjacentHTML(where, ''); if (where === 'beforeend') this.appendChild(h); else if (where === 'afterbegin') this.insertBefore(h, this.firstChild); else if (where === 'beforebegin') this.parentNode.insertBefore(h, this); else this.parentNode.insertBefore(h, this.nextSibling); return h; };
P.insertAdjacentText = function (where, t) { this.insertAdjacentElement(where, doc.createTextNode(t)); };
P.click = function () { G.__dispatch(this, 'click'); };
P.focus = P.blur = P.scrollIntoView = P.select = P.setSelectionRange = function () {};
P.submit = function () { var f = this; f.__submit = true; __changed(); };
P.reset = function () {};
P.getClientRects = function () { return [this.getBoundingClientRect()]; };
P.normalize = function () {};
P.isEqualNode = function (o) { return o && this.outerHTML === o.outerHTML; };
P.isSameNode = function (o) { return this === o; };
P.compareDocumentPosition = function () { return 0; };
// (Ed10 V5) Properties pages also set, not just read (a getter alone throws in strict code).
Object.defineProperty(P, 'style', { configurable: true, get: function () { return styleOf(this); }, set: function (v) { this.setAttribute('style', String(v)); } });
Object.defineProperty(P, 'selectedIndex', { configurable: true,
    get: function () { var o = this.querySelectorAll('option'), v = this.value; for (var i = 0; i < o.length; i++) if ((o[i].getAttribute('value') || o[i].textContent) === v) return i; return -1; },
    set: function (k) { var o = this.querySelectorAll('option'); if (o[k]) this.value = o[k].getAttribute('value') !== null ? o[k].getAttribute('value') : o[k].textContent; } });
// (Ed10 V5) <video>/<audio> can't play yet: play() is refused the way a browser refuses autoplay.
P.play = function () { return Promise.reject(new DOMException('the Browser can\'t play video or sound yet', 'NotAllowedError')); };
P.pause = P.load = P.fastSeek = function () {};
P.canPlayType = function () { return ''; };
// (Ed10 V5) <canvas> can't be drawn on yet: getContext says so (null), as a browser without that kind would.
P.getContext = function () { return null; };
P.toDataURL = function () { return 'data:,'; };
P.toBlob = function (cb) { setTimeout(function () { cb(null); }, 0); };
// (Ed10 V5) A shadow root of its own (not drawn: its styles stay in it), not the element itself.
var shadows = new WeakMap();
P.attachShadow = function (o) {
    if (shadows.has(this)) throw new DOMException('this element already has a shadow root', 'NotSupportedError');
    var sr = doc.createElement('#shadow-root');
    sr.host = this; sr.mode = o && o.mode || 'open'; sr.adoptedStyleSheets = []; sr.delegatesFocus = !!(o && o.delegatesFocus);
    sr.getElementById = function (id) { return this.querySelector('#' + CSS.escape(id)); };
    shadows.set(this, sr);
    return sr;
};
Object.defineProperty(P, 'shadowRoot', { configurable: true, get: function () { var sr = shadows.get(this); return sr && sr.mode === 'open' ? sr : null; } });
P.getRootNode = function () { var n = this; while (n.parentNode) n = n.parentNode; return n; };   /* (the document, a shadow root, or a detached part's top) */
P.animate = function () { return { finished: Promise.resolve(), cancel: function () {}, play: function () {}, pause: function () {} }; };
P.scrollTo = P.scroll = P.scrollBy = function () {};

// el.style: reads and writes the style="" attribute
function camelToKebab(k) { return k === 'cssFloat' ? 'float' : k.replace(/[A-Z]/g, function (c) { return '-' + c.toLowerCase(); }); }
function parseStyle(s) {
    var m = {};
    (s || '').split(';').forEach(function (d) { var i = d.indexOf(':'); if (i > 0) m[d.slice(0, i).trim().toLowerCase()] = d.slice(i + 1).trim(); });
    return m;
}
function writeStyle(el, m) { var out = []; for (var k in m) if (m[k] !== '' && m[k] != null) out.push(k + ': ' + m[k]); el.setAttribute('style', out.join('; ')); }
function styleOf(el) {
    return new Proxy({}, {
        get: function (t, k) {
            var m = parseStyle(el.getAttribute('style'));
            if (k === 'cssText') return el.getAttribute('style') || '';
            if (k === 'setProperty') return function (p, v) { var m2 = parseStyle(el.getAttribute('style')); m2[p] = v; writeStyle(el, m2); };
            if (k === 'removeProperty') return function (p) { var m2 = parseStyle(el.getAttribute('style')); var o = m2[p]; delete m2[p]; writeStyle(el, m2); return o || ''; };
            if (k === 'getPropertyValue') return function (p) { return parseStyle(el.getAttribute('style'))[p] || ''; };
            if (k === 'getPropertyPriority') return function () { return ''; };
            if (typeof k !== 'string') return undefined;
            return m[camelToKebab(k)] || '';
        },
        has: function (t, k) { return typeof k === 'string'; },        /* (Ed10 V5: 'opacity' in el.style, as animation libraries ask) */
        set: function (t, k, v) {
            if (k === 'cssText') { el.setAttribute('style', String(v)); return true; }
            var m = parseStyle(el.getAttribute('style'));
            m[camelToKebab(String(k))] = v === null || v === undefined ? '' : String(v);
            writeStyle(el, m);
            return true;
        }
    });
}
function classListOf(el) {
    function get() { return (el.getAttribute('class') || '').split(/\s+/).filter(Boolean); }
    function set(a) { el.setAttribute('class', a.join(' ')); }
    var cl = {
        add: function () { var a = get(); for (var i = 0; i < arguments.length; i++) if (a.indexOf(arguments[i]) < 0) a.push(arguments[i]); set(a); },
        remove: function () { var r = Array.prototype.slice.call(arguments); set(get().filter(function (c) { return r.indexOf(c) < 0; })); },
        contains: function (c) { return get().indexOf(c) >= 0; },
        toggle: function (c, force) { var on = force === undefined ? !cl.contains(c) : !!force; if (on) cl.add(c); else cl.remove(c); return on; },
        replace: function (a, b) { if (!cl.contains(a)) return false; cl.remove(a); cl.add(b); return true; },
        item: function (i) { return get()[i] || null; },
        forEach: function (f) { get().forEach(f); },
        toString: function () { return get().join(' '); }
    };
    Object.defineProperty(cl, 'length', { get: function () { return get().length; } });
    Object.defineProperty(cl, 'value', { get: function () { return get().join(' '); } });
    return cl;
}
function datasetOf(el) {
    return new Proxy({}, {
        get: function (t, k) { if (typeof k !== 'string') return undefined; var v = el.getAttribute('data-' + camelToKebab(k)); return v === null ? undefined : v; },
        set: function (t, k, v) { el.setAttribute('data-' + camelToKebab(String(k)), String(v)); return true; },
        deleteProperty: function (t, k) { el.removeAttribute('data-' + camelToKebab(String(k))); return true; },
        has: function (t, k) { return el.getAttribute('data-' + camelToKebab(String(k))) !== null; },
        ownKeys: function () { return el.__attrNames().filter(function (a) { return a.indexOf('data-') === 0; }).map(function (a) { return a.slice(5).replace(/-([a-z])/g, function (m, c) { return c.toUpperCase(); }); }); },
        getOwnPropertyDescriptor: function (t, k) { return { enumerable: true, configurable: true, value: this.get(t, k) }; }
    });
}

// ---------- The document ----------
defs(doc, {
    documentElement: function () { return doc.querySelector('html'); },
    body: function () { return doc.querySelector('body'); },
    head: function () { return doc.querySelector('head'); },
    currentScript: function () { return G.__currentScript || null; },
    forms: function () { return doc.querySelectorAll('form'); },
    images: function () { return doc.querySelectorAll('img'); },
    links: function () { return doc.querySelectorAll('a[href]'); },
    scripts: function () { return doc.querySelectorAll('script'); },
    activeElement: function () { return doc.body; },
    defaultView: function () { return G; },
    URL: function () { return __url(); },
    documentURI: function () { return __url(); },
    domain: function () { return location.hostname; },
    referrer: function () { return ''; },
    characterSet: function () { return 'UTF-8'; },
    compatMode: function () { return 'CSS1Compat'; },
    visibilityState: function () { return 'visible'; },
    hidden: function () { return false; },
    fonts: function () { return { ready: Promise.resolve(), load: function () { return Promise.resolve([]); }, check: function () { return true; } }; }
});
var readyState = 'loading';
Object.defineProperty(doc, 'readyState', { get: function () { return readyState; } });
Object.defineProperty(doc, 'title', {
    get: function () { var t = doc.querySelector('title'); return t ? t.textContent.trim() : ''; },
    set: function (v) { var t = doc.querySelector('title'); if (!t) { t = doc.createElement('title'); (doc.head || doc.documentElement).appendChild(t); } t.textContent = v; }
});
Object.defineProperty(doc, 'cookie', { get: function () { return __cookie(); }, set: function (v) { __cookie(String(v)); } });
doc.createDocumentFragment = function () { return doc.createElement('#fragment'); };
doc.createComment = function () { return doc.createTextNode(''); };
doc.createElementNS = function (ns, t) { return doc.createElement(t); };
doc.createEvent = function () { var e = new Event(''); e.initEvent = function (t, b, c) { this.type = t; this.bubbles = b; this.cancelable = c; }; e.initCustomEvent = function (t, b, c, d) { this.initEvent(t, b, c); this.detail = d; }; return e; };
doc.getElementsByName = function (n) { return doc.querySelectorAll('[name="' + n + '"]'); };
doc.hasFocus = function () { return true; };
doc.execCommand = function () { return false; };
doc.write = doc.writeln = function () {
    var html = Array.prototype.join.call(arguments, ''), s = G.__currentScript;
    var t = doc.createElement('div'); t.innerHTML = html;
    var target = s && s.parentNode ? s.parentNode : doc.body, before = s ? s.nextSibling : null;
    kids(t).forEach(function (n) { target.insertBefore(n, before); });
};
doc.open = doc.close = function () {};

// ---------- Style sheets (Ed10 V5) ----------
// Enough of the CSS object model for CSS-in-JS libraries (styled-components,
// emotion): <style>.sheet with insertRule/deleteRule/cssRules, and
// document.styleSheets. Rules added this way are written back into the
// <style> element's text (all at once, see flushSheets), where the
// Browser's CSS reads them.
var sheets = new WeakMap(), dirtySheets = [], flushDue = false;
function CSSStyleSheet(owner) {
    this.ownerNode = owner; this.cssRules = []; this.disabled = false; this._own = '';
    this.href = owner && owner.tagName === 'LINK' ? owner.href : null;
    this.media = { mediaText: owner && owner.getAttribute('media') || '' };
}
CSSStyleSheet.prototype.insertRule = function (text, i) {
    i = i === undefined ? 0 : i | 0;
    if (i < 0 || i > this.cssRules.length) throw new Error('IndexSizeError');
    this.cssRules.splice(i, 0, { cssText: String(text), parentStyleSheet: this });
    this._dirty();
    return i;
};
CSSStyleSheet.prototype.deleteRule = function (i) { this.cssRules.splice(i | 0, 1); this._dirty(); };
CSSStyleSheet.prototype.addRule = function (sel, body, i) { return this.insertRule(sel + '{' + body + '}', i === undefined ? this.cssRules.length : i); };
CSSStyleSheet.prototype.removeRule = CSSStyleSheet.prototype.deleteRule;
CSSStyleSheet.prototype.replaceSync = function (t) { this.cssRules = [{ cssText: String(t), parentStyleSheet: this }]; this._dirty(); };
CSSStyleSheet.prototype.replace = function (t) { this.replaceSync(t); return Promise.resolve(this); };
CSSStyleSheet.prototype._dirty = function () {
    if (!this._changed && this.ownerNode && this.ownerNode.tagName === 'STYLE') { this._changed = true; dirtySheets.push(this); }
    if (!flushDue) { flushDue = true; queueMicrotask(flushSheets); }   /* (once per task, not per rule) */
};
Object.defineProperty(CSSStyleSheet.prototype, 'rules', { get: function () { return this.cssRules; } });
G.CSSStyleSheet = CSSStyleSheet;
G.StyleSheet = CSSStyleSheet;
function sheetOf(n) {
    var t = n.tagName;
    if (t !== 'STYLE' && !(t === 'LINK' && /stylesheet/i.test(n.getAttribute('rel') || ''))) return null;
    var sh = sheets.get(n);
    if (!sh) { sh = new CSSStyleSheet(n); if (t === 'STYLE') sh._own = n.textContent; sheets.set(n, sh); }
    return sh;
}
Object.defineProperty(P, 'sheet', { get: function () { return this.nodeType === 1 ? sheetOf(this) : null; }, configurable: true });
Object.defineProperty(doc, 'styleSheets', { get: function () {
    var out = [], all = doc.querySelectorAll('style, link[rel~="stylesheet"]');
    for (var i = 0; i < all.length; i++) { var sh = sheetOf(all[i]); if (sh) out.push(sh); }
    out.item = function (k) { return this[k] || null; };
    return out;
} });
doc.adoptedStyleSheets = [];
// Writes changed sheets' rules into their <style> elements.
function flushSheets() {
    flushDue = false;
    var list = dirtySheets; dirtySheets = [];
    for (var i = 0; i < list.length; i++) {
        var sh = list[i], parts = [sh._own];
        sh._changed = false;
        for (var k = 0; k < sh.cssRules.length; k++) parts.push(sh.cssRules[k].cssText);
        sh.ownerNode.textContent = parts.join('\n');
    }
}
G.__flushSheets = flushSheets;

// ---------- Where the page is ----------
function URL(u, base) {
    var s = String(u);
    var absolute = /^[a-zA-Z][a-zA-Z0-9+.-]*:/.test(s);
    if (!absolute && base === undefined) throw new TypeError('Invalid URL: ' + s);   /* (Ed10 V5: as browsers do; it used the page's address) */
    var abs = absolute ? s : resolve(String(base instanceof URL ? base.href : base), s);
    var m = /^([a-zA-Z][a-zA-Z0-9+.-]*:)(?:\/\/([^\/?#:]*)(?::(\d+))?)?([^?#]*)(\?[^#]*)?(#.*)?$/.exec(abs);
    if (!m) throw new TypeError('Invalid URL: ' + s);
    this.protocol = m[1].toLowerCase(); this.hostname = (m[2] || '').toLowerCase(); this.port = m[3] || '';
    this.pathname = m[4] || '/'; this.search = m[5] && m[5] !== '?' ? m[5] : ''; this.hash = m[6] && m[6] !== '#' ? m[6] : '';
    this.username = ''; this.password = '';
    this.searchParams = new URLSearchParams(this.search);
    var self = this;
    this.searchParams.__changed = function () { var q = self.searchParams.toString(); self.search = q ? '?' + q : ''; };
}
function resolve(base, rel) {
    var m = /^([a-zA-Z][a-zA-Z0-9+.-]*:)(\/\/[^\/?#]*)?([^?#]*)/.exec(base) || ['', 'https:', '', '/'];
    if (rel.indexOf('//') === 0) return m[1] + rel;
    if (rel.charAt(0) === '/') return m[1] + (m[2] || '') + rel;
    if (rel.charAt(0) === '?') return m[1] + (m[2] || '') + m[3] + rel;
    if (rel.charAt(0) === '#') return base.replace(/#.*$/, '') + rel;
    var dir = m[3].replace(/[^\/]*$/, '') || '/', parts = (dir + rel).split('/'), out = [];
    parts.forEach(function (p, i) { if (p === '..') { if (out.length > 1) out.pop(); } else if (p !== '.' || i === parts.length - 1) out.push(p === '.' ? '' : p); });
    return m[1] + (m[2] || '') + out.join('/');
}
Object.defineProperties(URL.prototype, {
    host: { get: function () { return this.hostname + (this.port ? ':' + this.port : ''); } },
    origin: { get: function () { return this.protocol + '//' + this.host; } },
    href: { get: function () { return this.protocol + (this.hostname ? '//' + this.host : '') + this.pathname + this.search + this.hash; } }
});
URL.prototype.toString = URL.prototype.toJSON = function () { return this.href; };
URL.canParse = function (u, base) { try { new URL(u, base); return true; } catch (e) { return false; } };   /* (Ed10 V5) */
URL.parse = function (u, base) { try { return new URL(u, base); } catch (e) { return null; } };
URL.createObjectURL = function () { return 'about:blank'; };
URL.revokeObjectURL = function () {};
G.URL = URL;
function URLSearchParams(init) {
    this._l = [];
    if (typeof init === 'string') {
        init.replace(/^\?/, '').split('&').forEach(function (kv) {
            if (!kv) return;
            var i = kv.indexOf('='), k = i < 0 ? kv : kv.slice(0, i), v = i < 0 ? '' : kv.slice(i + 1);
            this._l.push([decodeURIComponent(k.replace(/\+/g, ' ')), decodeURIComponent(v.replace(/\+/g, ' '))]);
        }, this);
    } else if (init && typeof init === 'object') for (var k in init) this._l.push([k, String(init[k])]);
}
URLSearchParams.prototype = {
    get: function (k) { for (var i = 0; i < this._l.length; i++) if (this._l[i][0] === k) return this._l[i][1]; return null; },
    getAll: function (k) { return this._l.filter(function (p) { return p[0] === k; }).map(function (p) { return p[1]; }); },
    has: function (k) { return this.get(k) !== null; },
    set: function (k, v) { this.delete(k); this._l.push([k, String(v)]); this.__changed && this.__changed(); },
    append: function (k, v) { this._l.push([k, String(v)]); this.__changed && this.__changed(); },
    'delete': function (k) { this._l = this._l.filter(function (p) { return p[0] !== k; }); this.__changed && this.__changed(); },
    forEach: function (f) { this._l.forEach(function (p) { f(p[1], p[0]); }); },
    toString: function () { return this._l.map(function (p) { return encodeURIComponent(p[0]) + '=' + encodeURIComponent(p[1]); }).join('&'); },
    entries: function () { return this._l.slice()[Symbol.iterator](); },
    keys: function () { return this._l.map(function (p) { return p[0]; })[Symbol.iterator](); }
};
G.URLSearchParams = URLSearchParams;

var location = {};
['href', 'protocol', 'host', 'hostname', 'port', 'pathname', 'search', 'hash', 'origin'].forEach(function (k) {
    Object.defineProperty(location, k, {
        get: function () { return new URL(__url())[k]; },
        set: function (v) { if (k === 'href') __navigate(String(v), false); else if (k === 'hash') {} else { var u = new URL(__url()); u[k] = v; __navigate(u.href, false); } },
        enumerable: true
    });
});
location.assign = function (u) { __navigate(String(u), false); };
location.replace = function (u) { __navigate(String(u), true); };
location.reload = function () { __navigate(__url(), true); };
location.toString = function () { return __url(); };
Object.defineProperty(G, 'location', { get: function () { return location; }, set: function (v) { __navigate(String(v), false); } });
Object.defineProperty(doc, 'location', { get: function () { return location; }, set: function (v) { __navigate(String(v), false); } });
G.history = { length: 1, state: null, pushState: function (s) { this.state = s; }, replaceState: function (s) { this.state = s; },
              back: function () {}, forward: function () {}, go: function () {} };

// ---------- The window ----------
G.navigator = { userAgent: 'Mozilla/5.0 (CrimsonOS 8) Crimson/8', appName: 'Netscape', appVersion: '5.0 (CrimsonOS 8)',
                platform: 'Crimson OS', language: 'en', languages: ['en'], cookieEnabled: true, onLine: true, vendor: 'Crimson OS',
                hardwareConcurrency: 1, maxTouchPoints: 0, doNotTrack: '1', webdriver: false,
                sendBeacon: function () { return true; }, clipboard: { writeText: function () { return Promise.resolve(); } },
                serviceWorker: undefined, mediaDevices: undefined };
Object.defineProperty(G, 'innerWidth', { get: function () { return __viewport()[0]; } });
Object.defineProperty(G, 'innerHeight', { get: function () { return __viewport()[1]; } });
Object.defineProperty(G, 'outerWidth', { get: function () { return __viewport()[0]; } });
Object.defineProperty(G, 'outerHeight', { get: function () { return __viewport()[1]; } });
Object.defineProperty(G, 'scrollY', { get: function () { return __scroll(); } });
Object.defineProperty(G, 'pageYOffset', { get: function () { return __scroll(); } });
G.scrollX = G.pageXOffset = 0;
G.devicePixelRatio = 1;
G.screen = { width: 1280, height: 720, availWidth: 1280, availHeight: 720, colorDepth: 24, pixelDepth: 24 };
G.scrollTo = G.scroll = function (x, y) { if (typeof x === 'object' && x) y = x.top; if (y !== undefined) __scroll(y | 0); };
G.scrollBy = function (x, y) { if (typeof x === 'object' && x) y = x.top; __scroll((__scroll() + (y | 0)) | 0); };
G.getComputedStyle = function (el) {
    var s = el && el.getAttribute ? parseStyle(el.getAttribute('style')) : {};
    return new Proxy({}, { get: function (t, k) {
        if (k === 'getPropertyValue') return function (p) { return p === 'display' ? el.__display() : (s[p] || ''); };
        if (k === 'display') return el.__display();
        if (typeof k !== 'string') return undefined;
        return s[camelToKebab(k)] || '';
    } });
};
G.matchMedia = function (q) {
    var w = __viewport()[0], m = /(min|max)-width:\s*(\d+)/.exec(q), ok = false;
    if (m) ok = m[1] === 'min' ? w >= +m[2] : w <= +m[2];
    return { matches: ok, media: q, addListener: function () {}, removeListener: function () {}, addEventListener: function () {}, removeEventListener: function () {} };
};
G.getSelection = function () { return { toString: function () { return ''; }, removeAllRanges: function () {}, addRange: function () {}, rangeCount: 0 }; };
G.focus = G.blur = G.print = G.close = G.stop = function () {};
G.open = function (u) { if (u) __navigate(String(u), false); return null; };
G.postMessage = function () {};
G.btoa = function (s) {
    var c = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/', o = '', i = 0;
    s = String(s);
    while (i < s.length) {
        var a = s.charCodeAt(i++), b = s.charCodeAt(i++), d = s.charCodeAt(i++), n = (a << 16) | ((b || 0) << 8) | (d || 0);
        o += c[n >> 18 & 63] + c[n >> 12 & 63] + (isNaN(b) ? '=' : c[n >> 6 & 63]) + (isNaN(d) ? '=' : c[n & 63]);
    }
    return o;
};
G.atob = function (s) {
    var c = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/', o = '', bits = 0, v = 0;
    String(s).replace(/[^A-Za-z0-9+\/]/g, '').split('').forEach(function (ch) { v = (v << 6) | c.indexOf(ch); bits += 6; if (bits >= 8) { bits -= 8; o += String.fromCharCode((v >> bits) & 255); } });
    return o;
};

// Storage: kept while the page is open (not yet saved between visits)
function Storage() { this._d = {}; }
Storage.prototype = {
    getItem: function (k) { return Object.prototype.hasOwnProperty.call(this._d, k) ? this._d[k] : null; },
    setItem: function (k, v) { this._d[k] = String(v); },
    removeItem: function (k) { delete this._d[k]; },
    clear: function () { this._d = {}; },
    key: function (i) { return Object.keys(this._d)[i] || null; },
    get length() { return Object.keys(this._d).length; }
};
G.localStorage = new Storage();
G.sessionStorage = new Storage();

// Observers the page uses to learn about itself: everything counts as visible at once.
G.IntersectionObserver = function (cb) { this._cb = cb; };
G.IntersectionObserver.prototype = {
    observe: function (el) { var cb = this._cb, self = this; setTimeout(function () { cb([{ target: el, isIntersecting: true, intersectionRatio: 1, boundingClientRect: el.getBoundingClientRect() }], self); }, 0); },
    unobserve: function () {}, disconnect: function () {}, takeRecords: function () { return []; }
};
// (Ed10 V5) MutationObserver, for real: the tree's changing calls (in js.c)
// are wrapped so they report to the observers watching that part.
var observers = [];
function MutationObserver(cb) { this._cb = cb; this._on = []; this._q = []; this._due = false; }
MutationObserver.prototype.observe = function (target, o) {
    o = o || {};
    if (o.attributeFilter || o.attributeOldValue) o.attributes = o.attributes !== false;
    if (o.characterDataOldValue) o.characterData = o.characterData !== false;
    for (var i = 0; i < this._on.length; i++) if (this._on[i].t === target) { this._on[i].o = o; return; }
    this._on.push({ t: target, o: o });
    if (observers.indexOf(this) < 0) observers.push(this);
};
MutationObserver.prototype.disconnect = function () { this._on = []; this._q = []; var i = observers.indexOf(this); if (i >= 0) observers.splice(i, 1); };
MutationObserver.prototype.takeRecords = function () { var q = this._q; this._q = []; return q; };
G.MutationObserver = G.WebKitMutationObserver = MutationObserver;
function mutated(target, rec) {
    if (!observers.length) return;
    for (var i = 0; i < observers.length; i++) {
        var mo = observers[i];
        for (var k = 0; k < mo._on.length; k++) {
            var w = mo._on[k], o = w.o, n = target, hit = false;
            while (n) { if (n === w.t) { hit = n === target || o.subtree; break; } n = n.parentNode; }
            if (!hit) continue;
            if (rec.type === 'childList' && !o.childList) continue;
            if (rec.type === 'attributes' && (!o.attributes || (o.attributeFilter && o.attributeFilter.indexOf(rec.attributeName) < 0))) continue;
            if (rec.type === 'characterData' && !o.characterData) continue;
            var r = { type: rec.type, target: target, addedNodes: rec.addedNodes || [], removedNodes: rec.removedNodes || [],
                      previousSibling: rec.previousSibling || null, nextSibling: rec.nextSibling || null,
                      attributeName: rec.attributeName || null, attributeNamespace: null,
                      oldValue: (rec.type === 'attributes' && o.attributeOldValue) || (rec.type === 'characterData' && o.characterDataOldValue) ? rec.oldValue : null };
            mo._q.push(r);
            if (!mo._due) { mo._due = true; queueMicrotask(deliver.bind(null, mo)); }
            break;
        }
    }
}
function deliver(mo) {
    mo._due = false;
    var q = mo.takeRecords();
    if (q.length) { try { mo._cb.call(mo, q, mo); } catch (e) { console.error(e); } }
}
(function () {
    var ap = P.appendChild, ib = P.insertBefore, rc = P.removeChild, rp = P.replaceChild, sa = P.setAttribute, ra = P.removeAttribute;
    function added(c) { return c.nodeName === '#FRAGMENT' ? kids(c) : [c]; }
    P.appendChild = function (c) {
        if (!observers.length) return ap.call(this, c);
        var list = added(c), old = c.parentNode; if (old && old !== this) mutated(old, { type: 'childList', removedNodes: [c] });
        var prev = this.lastChild, r = ap.call(this, c);
        mutated(this, { type: 'childList', addedNodes: list, previousSibling: prev });
        return r;
    };
    P.insertBefore = function (c, before) {
        if (!observers.length) return ib.call(this, c, before);
        var list = added(c), old = c.parentNode; if (old && old !== this) mutated(old, { type: 'childList', removedNodes: [c] });
        var r = ib.call(this, c, before);
        mutated(this, { type: 'childList', addedNodes: list, nextSibling: before || null });
        return r;
    };
    P.removeChild = function (c) {
        if (!observers.length) return rc.call(this, c);
        var prev = c.previousSibling, next = c.nextSibling, r = rc.call(this, c);
        mutated(this, { type: 'childList', removedNodes: [c], previousSibling: prev, nextSibling: next });
        return r;
    };
    P.replaceChild = function (c, old) {
        if (!observers.length) return rp.call(this, c, old);
        var list = added(c), r = rp.call(this, c, old);
        mutated(this, { type: 'childList', addedNodes: list, removedNodes: [old] });
        return r;
    };
    P.setAttribute = function (k, v) {
        if (!observers.length) return sa.call(this, k, v);
        var old = this.getAttribute(k); sa.call(this, k, v);
        mutated(this, { type: 'attributes', attributeName: String(k).toLowerCase(), oldValue: old });
    };
    P.removeAttribute = function (k) {
        if (!observers.length) return ra.call(this, k);
        var old = this.getAttribute(k); ra.call(this, k);
        if (old !== null) mutated(this, { type: 'attributes', attributeName: String(k).toLowerCase(), oldValue: old });
    };
    ['textContent', 'innerHTML', 'data', 'nodeValue'].forEach(function (k) {
        var d = Object.getOwnPropertyDescriptor(P, k);
        if (!d || !d.set) return;
        Object.defineProperty(P, k, { get: d.get, configurable: true, set: function (v) {
            if (!observers.length) return d.set.call(this, v);
            if (this.nodeType === 3) { var old = this.data; d.set.call(this, v); mutated(this, { type: 'characterData', oldValue: old }); return; }
            var gone = kids(this); d.set.call(this, v);
            mutated(this, { type: 'childList', addedNodes: kids(this), removedNodes: gone });
        } });
    });
})();
G.ResizeObserver = function () {};
G.ResizeObserver.prototype = { observe: function () {}, unobserve: function () {}, disconnect: function () {} };
G.CSS = { supports: function () { return false; }, escape: function (s) { return String(s).replace(/([^\w-])/g, '\\$1'); } };
G.Node = function () {}; G.Node.prototype = P; G.Node.ELEMENT_NODE = 1; G.Node.TEXT_NODE = 3; G.Node.DOCUMENT_NODE = 9;
G.Element = function Element() {}; G.Element.prototype = P; G.HTMLElement = G.Element;   /* (its own function: Element and Node answer instanceof differently) */
// (Ed10 V5) The kinds of element, all of them: `x instanceof HTMLInputElement`
// asks the element's tag (it used to be true for any node, and kinds left out
// were "not defined", which stopped GitHub's scripts).
var plainHasInstance = Function.prototype[Symbol.hasInstance];
function kind(F, test) {
    Object.defineProperty(F, Symbol.hasInstance, { configurable: true, value: function (x) {
        if (this !== F) return plainHasInstance.call(this, x);            /* (a class extending it) */
        return !!x && typeof x === 'object' && plainHasInstance.call(G.Node, x) && test(x);
    } });
    return F;
}
function iface(name, test) { var F = function () { throw new TypeError('Illegal constructor'); }; F.prototype = P; G[name] = kind(F, test); }
function tags(list) { var set = {}; list.split(' ').forEach(function (t) { set[t] = true; }); return function (x) { return x.nodeType === 1 && set[x.localName] === true; }; }
kind(G.Node, function () { return true; });
kind(G.Element, function (x) { return x.nodeType === 1; });
iface('Text', function (x) { return x.nodeType === 3; });
iface('CharacterData', function (x) { return x.nodeType === 3; });
iface('Comment', function () { return false; });
iface('Document', function (x) { return x.nodeType === 9; });
iface('HTMLDocument', function (x) { return x.nodeType === 9; });
iface('DocumentFragment', function (x) { return x.nodeName === '#FRAGMENT' || x.nodeName === '#SHADOW-ROOT'; });
var SVG_TAGS = 'svg g path circle rect line polyline polygon ellipse text tspan textpath defs use symbol clippath mask pattern lineargradient radialgradient stop image foreignobject marker filter fegaussianblur feoffset feblend fecolormatrix animate animatetransform desc metadata switch view';
iface('SVGElement', tags(SVG_TAGS));
iface('SVGGraphicsElement', tags(SVG_TAGS));
iface('SVGSVGElement', tags('svg'));
iface('SVGPathElement', tags('path'));
iface('SVGUseElement', tags('use'));
iface('SVGTextElement', tags('text'));
iface('SVGGElement', tags('g'));
var HTML_KINDS = {
    HTMLAnchorElement: 'a', HTMLAreaElement: 'area', HTMLAudioElement: 'audio', HTMLBRElement: 'br',
    HTMLBaseElement: 'base', HTMLBodyElement: 'body', HTMLButtonElement: 'button', HTMLCanvasElement: 'canvas',
    HTMLDListElement: 'dl', HTMLDataElement: 'data', HTMLDataListElement: 'datalist', HTMLDetailsElement: 'details',
    HTMLDialogElement: 'dialog', HTMLDivElement: 'div', HTMLEmbedElement: 'embed', HTMLFieldSetElement: 'fieldset',
    HTMLFormElement: 'form', HTMLHRElement: 'hr', HTMLHeadElement: 'head', HTMLHeadingElement: 'h1 h2 h3 h4 h5 h6',
    HTMLHtmlElement: 'html', HTMLIFrameElement: 'iframe', HTMLImageElement: 'img', HTMLInputElement: 'input',
    HTMLLIElement: 'li', HTMLLabelElement: 'label', HTMLLegendElement: 'legend', HTMLLinkElement: 'link',
    HTMLMapElement: 'map', HTMLMediaElement: 'audio video', HTMLMenuElement: 'menu', HTMLMetaElement: 'meta',
    HTMLMeterElement: 'meter', HTMLModElement: 'ins del', HTMLOListElement: 'ol', HTMLObjectElement: 'object',
    HTMLOptGroupElement: 'optgroup', HTMLOptionElement: 'option', HTMLOutputElement: 'output', HTMLParagraphElement: 'p',
    HTMLPictureElement: 'picture', HTMLPreElement: 'pre listing xmp', HTMLProgressElement: 'progress', HTMLQuoteElement: 'q blockquote',
    HTMLScriptElement: 'script', HTMLSelectElement: 'select', HTMLSlotElement: 'slot', HTMLSourceElement: 'source',
    HTMLSpanElement: 'span', HTMLStyleElement: 'style', HTMLTableCaptionElement: 'caption', HTMLTableCellElement: 'td th',
    HTMLTableColElement: 'col colgroup', HTMLTableElement: 'table', HTMLTableRowElement: 'tr', HTMLTableSectionElement: 'thead tbody tfoot',
    HTMLTemplateElement: 'template', HTMLTextAreaElement: 'textarea', HTMLTimeElement: 'time', HTMLTitleElement: 'title',
    HTMLTrackElement: 'track', HTMLUListElement: 'ul', HTMLVideoElement: 'video', HTMLUnknownElement: ''
};
for (var kname in HTML_KINDS) iface(kname, tags(HTML_KINDS[kname]));

// ---------- (Ed10 V5) More of the web's API ----------
// EventTarget for objects that aren't nodes (and classes extending it).
function EventTarget() {}
EventTarget.prototype.addEventListener = function (t, f, o) { add(this, t, f, o); };
EventTarget.prototype.removeEventListener = function (t, f) { remove(this, t, f); };
EventTarget.prototype.dispatchEvent = function (ev) { ev.target = this; fire(this, ev); return !ev.defaultPrevented; };
G.EventTarget = EventTarget;
Object.setPrototypeOf(P, EventTarget.prototype);          /* (so a node is an EventTarget too) */

function DOMException(message, name) {
    var e = new Error(message === undefined ? '' : String(message));
    Object.setPrototypeOf(e, DOMException.prototype);
    e.name = name || 'Error';
    e.code = { IndexSizeError: 1, NotFoundError: 8, NotSupportedError: 9, SyntaxError: 12, AbortError: 20, QuotaExceededError: 22, TimeoutError: 23, DataCloneError: 25 }[e.name] || 0;
    return e;
}
DOMException.prototype = Object.create(Error.prototype);
DOMException.prototype.constructor = DOMException;
DOMException.ABORT_ERR = 20; DOMException.TIMEOUT_ERR = 23;
G.DOMException = DOMException;

function AbortSignal() { this.aborted = false; this.reason = undefined; this.onabort = null; }
AbortSignal.prototype = Object.create(EventTarget.prototype);
AbortSignal.prototype.constructor = AbortSignal;
AbortSignal.prototype.throwIfAborted = function () { if (this.aborted) throw this.reason; };
AbortSignal.prototype._abort = function (reason) {
    if (this.aborted) return;
    this.aborted = true;
    this.reason = reason === undefined ? new DOMException('signal is aborted without reason', 'AbortError') : reason;
    this.dispatchEvent(new Event('abort'));
};
AbortSignal.abort = function (r) { var s = new AbortSignal(); s._abort(r); return s; };
AbortSignal.timeout = function (ms) { var s = new AbortSignal(); setTimeout(function () { s._abort(new DOMException('signal timed out', 'TimeoutError')); }, ms); return s; };
AbortSignal.any = function (list) {
    var s = new AbortSignal();
    Array.prototype.forEach.call(list || [], function (l) {
        if (l.aborted) s._abort(l.reason);
        else l.addEventListener('abort', function () { s._abort(l.reason); });
    });
    return s;
};
function AbortController() { this.signal = new AbortSignal(); }
AbortController.prototype.abort = function (r) { this.signal._abort(r); };
G.AbortSignal = AbortSignal; G.AbortController = AbortController;

G.structuredClone = function (value) {
    var seen = new Map();
    function c(x) {
        if (typeof x === 'function' || typeof x === 'symbol') throw new DOMException('it could not be cloned', 'DataCloneError');
        if (x === null || typeof x !== 'object') return x;
        if (seen.has(x)) return seen.get(x);
        var r;
        if (x instanceof Date) r = new Date(x.getTime());
        else if (x instanceof RegExp) r = new RegExp(x.source, x.flags);
        else if (x instanceof ArrayBuffer) r = x.slice(0);
        else if (x instanceof DataView) r = new DataView(x.buffer.slice(x.byteOffset, x.byteOffset + x.byteLength));
        else if (ArrayBuffer.isView(x)) r = x.slice();
        else if (x instanceof Error) { r = new Error(x.message); r.name = x.name; }
        else if (x instanceof Map) { r = new Map(); seen.set(x, r); x.forEach(function (v, k) { r.set(c(k), c(v)); }); return r; }
        else if (x instanceof Set) { r = new Set(); seen.set(x, r); x.forEach(function (v) { r.add(c(v)); }); return r; }
        else if (plainHasInstance.call(G.Node, x)) throw new DOMException('a page element can not be cloned', 'DataCloneError');   /* (a real one: plain objects may have a nodeType field) */
        else { r = Array.isArray(x) ? [] : {}; seen.set(x, r); Object.keys(x).forEach(function (k) { r[k] = c(x[k]); }); return r; }
        seen.set(x, r);
        return r;
    }
    return c(value);
};

// crypto: random numbers from Crimson OS's own source (good enough for keys)
G.crypto = {
    getRandomValues: function (a) {
        if (!a || !ArrayBuffer.isView(a)) throw new TypeError('getRandomValues needs a typed array');
        if (a.byteLength > 65536) throw new DOMException('at most 65536 bytes at once', 'QuotaExceededError');
        var b = __randomBytes(a.byteLength), u = new Uint8Array(a.buffer, a.byteOffset, a.byteLength);
        for (var i = 0; i < b.length; i++) u[i] = b[i];
        return a;
    },
    randomUUID: function () {
        var b = __randomBytes(16), h = '';
        b[6] = b[6] & 15 | 64; b[8] = b[8] & 63 | 128;
        for (var i = 0; i < 16; i++) { h += (b[i] < 16 ? '0' : '') + b[i].toString(16); if (i === 3 || i === 5 || i === 7 || i === 9) h += '-'; }
        return h;
    }
};

// Blob, File, FormData (text kept as a string: enough for what pages send)
function Blob(parts, opts) {
    var s = '';
    Array.prototype.forEach.call(parts || [], function (p) {
        s += p instanceof Blob ? p._s : typeof p === 'string' ? p : (p instanceof ArrayBuffer || ArrayBuffer.isView(p)) ? new TextDecoder().decode(p) : String(p);
    });
    this._s = s; this.size = new TextEncoder().encode(s).length; this.type = opts && opts.type ? String(opts.type).toLowerCase() : '';
}
Blob.prototype.text = function () { return Promise.resolve(this._s); };
Blob.prototype.arrayBuffer = function () { return Promise.resolve(new TextEncoder().encode(this._s).buffer); };
Blob.prototype.slice = function (a, b, t) { return new Blob([this._s.slice(a, b)], { type: t }); };
function File(parts, name, opts) { Blob.call(this, parts, opts); this.name = String(name); this.lastModified = opts && opts.lastModified || Date.now(); }
File.prototype = Object.create(Blob.prototype);
File.prototype.constructor = File;
G.Blob = Blob; G.File = File;
function FormData(form) {
    this._e = [];
    var self = this;
    if (form && form.querySelectorAll) form.querySelectorAll('input,select,textarea').forEach(function (el) {
        var n = el.getAttribute('name'), t = (el.getAttribute('type') || '').toLowerCase();
        if (!n || el.hasAttribute('disabled') || /^(submit|button|reset|image|file)$/.test(t)) return;
        if ((t === 'checkbox' || t === 'radio') && !el.checked) return;
        self._e.push([n, el.value]);
    });
}
FormData.prototype = {
    append: function (k, v) { this._e.push([String(k), v instanceof Blob ? v : String(v)]); },
    set: function (k, v) { this.delete(k); this.append(k, v); },
    get: function (k) { for (var i = 0; i < this._e.length; i++) if (this._e[i][0] === String(k)) return this._e[i][1]; return null; },
    getAll: function (k) { return this._e.filter(function (e) { return e[0] === String(k); }).map(function (e) { return e[1]; }); },
    has: function (k) { return this.get(k) !== null; },
    delete: function (k) { this._e = this._e.filter(function (e) { return e[0] !== String(k); }); },
    entries: function () { return this._e.slice()[Symbol.iterator](); },
    keys: function () { return this._e.map(function (e) { return e[0]; })[Symbol.iterator](); },
    values: function () { return this._e.map(function (e) { return e[1]; })[Symbol.iterator](); },
    forEach: function (f, t) { this._e.slice().forEach(function (e) { f.call(t, e[1], e[0], this); }, this); },
    toString: function () { return new URLSearchParams(this._e.map(function (e) { return [e[0], String(e[1])]; })).toString(); }
};
FormData.prototype[Symbol.iterator] = FormData.prototype.entries;
FormData.prototype.constructor = FormData;
G.FormData = FormData;

// MessageChannel and window.postMessage: delivered as soon as the page is idle
function MessagePort() { this.onmessage = null; this._other = null; }
MessagePort.prototype = Object.create(EventTarget.prototype);
MessagePort.prototype.constructor = MessagePort;
MessagePort.prototype.postMessage = function (data) {
    var to = this._other;
    if (to) setTimeout(function () { var e = new Event('message'); e.data = data; e.ports = []; e.origin = ''; to.dispatchEvent(e); }, 0);
};
MessagePort.prototype.start = MessagePort.prototype.close = function () {};
function MessageChannel() { this.port1 = new MessagePort(); this.port2 = new MessagePort(); this.port1._other = this.port2; this.port2._other = this.port1; }
G.MessageChannel = MessageChannel; G.MessagePort = MessagePort;
G.BroadcastChannel = function (name) { this.name = String(name); this.onmessage = null; };
G.BroadcastChannel.prototype = Object.create(EventTarget.prototype);
G.BroadcastChannel.prototype.postMessage = G.BroadcastChannel.prototype.close = function () {};
G.postMessage = function (data) {
    setTimeout(function () { var e = new Event('message'); e.data = data; e.source = G; e.origin = location.origin; e.ports = []; fire(G, e); }, 0);
};

function DOMRect(x, y, w, h) { this.x = this.left = x || 0; this.y = this.top = y || 0; this.width = w || 0; this.height = h || 0; this.right = this.x + this.width; this.bottom = this.y + this.height; }
DOMRect.fromRect = function (r) { r = r || {}; return new DOMRect(r.x, r.y, r.width, r.height); };
G.DOMRect = G.DOMRectReadOnly = DOMRect;
G.PerformanceObserver = function () {};
G.PerformanceObserver.prototype = { observe: function () {}, disconnect: function () {}, takeRecords: function () { return []; } };
G.PerformanceObserver.supportedEntryTypes = [];
G.reportError = function (e) { console.error(e); };
G.isSecureContext = /^https:/.test(__url());
G.NodeList = function NodeList() {}; G.NodeList.prototype = Array.prototype;     /* (lists of elements are arrays here) */
G.HTMLCollection = function HTMLCollection() {}; G.HTMLCollection.prototype = Array.prototype;
G.ShadowRoot = function ShadowRoot() {}; G.ShadowRoot.prototype = P;

// A small Intl (QuickJS has none): English, enough for dates, numbers and plurals.
if (typeof G.Intl === 'undefined') (function () {
    var MON = ['January', 'February', 'March', 'April', 'May', 'June', 'July', 'August', 'September', 'October', 'November', 'December'];
    var DAY = ['Sunday', 'Monday', 'Tuesday', 'Wednesday', 'Thursday', 'Friday', 'Saturday'];
    var resolved = function (o) { var r = { locale: 'en-US', calendar: 'gregory', numberingSystem: 'latn', timeZone: (o && o.timeZone) || 'UTC' }; for (var k in o) if (!(k in r)) r[k] = o[k]; return r; };
    var supported = function () { return ['en-US']; };
    function DateTimeFormat(loc, o) { if (!(this instanceof DateTimeFormat)) return new DateTimeFormat(loc, o); this._o = o || {}; }
    DateTimeFormat.prototype.format = function (d) {
        d = d === undefined ? new Date() : new Date(d);
        if (isNaN(d.getTime())) throw new RangeError('Invalid time value');
        var o = this._o, out = [], two = function (n) { return (n < 10 ? '0' : '') + n; };
        if (o.dateStyle || o.timeStyle) o = { year: o.dateStyle ? 'numeric' : undefined, month: o.dateStyle === 'short' ? 'numeric' : o.dateStyle ? 'long' : undefined, day: o.dateStyle ? 'numeric' : undefined, hour: o.timeStyle ? 'numeric' : undefined, minute: o.timeStyle ? '2-digit' : undefined };
        var any = o.year || o.month || o.day || o.weekday || o.hour || o.minute || o.second;
        if (!any) o = { year: 'numeric', month: 'numeric', day: 'numeric' };
        if (o.weekday) out.push((o.weekday === 'long' ? DAY[d.getDay()] : DAY[d.getDay()].slice(0, 3)) + ',');
        if (o.month === 'long' || o.month === 'short') {
            var m = o.month === 'long' ? MON[d.getMonth()] : MON[d.getMonth()].slice(0, 3);
            out.push(o.day ? m + ' ' + d.getDate() + (o.year ? ',' : '') : m);
            if (o.year) out.push(String(d.getFullYear()));
        } else if (o.month || o.day || o.year) {
            var p = [];
            if (o.month) p.push(d.getMonth() + 1);
            if (o.day) p.push(o.day === '2-digit' ? two(d.getDate()) : d.getDate());
            if (o.year) p.push(o.year === '2-digit' ? two(d.getFullYear() % 100) : d.getFullYear());
            out.push(p.join('/') + (o.hour ? ',' : ''));
        }
        if (o.hour || o.minute) {
            var h = d.getHours(), h12 = o.hour12 !== false && o.hourCycle !== 'h23';
            var t = (h12 ? (h % 12 || 12) : two(h)) + (o.minute ? ':' + two(d.getMinutes()) : '') + (o.second ? ':' + two(d.getSeconds()) : '');
            out.push(t + (h12 ? (h < 12 ? ' AM' : ' PM') : ''));
        }
        return out.join(' ');
    };
    DateTimeFormat.prototype.formatToParts = function (d) { return [{ type: 'literal', value: this.format(d) }]; };
    DateTimeFormat.prototype.formatRange = function (a, b) { return this.format(a) + ' – ' + this.format(b); };
    DateTimeFormat.prototype.resolvedOptions = function () { return resolved(this._o); };
    DateTimeFormat.supportedLocalesOf = supported;
    function NumberFormat(loc, o) { if (!(this instanceof NumberFormat)) return new NumberFormat(loc, o); this._o = o || {}; }
    NumberFormat.prototype.format = function (n) {
        var o = this._o; n = Number(n);
        if (!isFinite(n)) return isNaN(n) ? 'NaN' : (n < 0 ? '-∞' : '∞');
        if (o.style === 'percent') n *= 100;
        var suffix = '';
        if (o.notation === 'compact') {
            var a = Math.abs(n);
            if (a >= 1e9) { n /= 1e9; suffix = 'B'; } else if (a >= 1e6) { n /= 1e6; suffix = 'M'; } else if (a >= 1e3) { n /= 1e3; suffix = 'K'; }
            if (suffix && o.maximumFractionDigits === undefined) o = Object.assign({}, o, { maximumFractionDigits: Math.abs(n) < 10 ? 1 : 0 });
        }
        var max = o.maximumFractionDigits !== undefined ? o.maximumFractionDigits : o.style === 'currency' ? 2 : o.style === 'percent' && !suffix ? 0 : 3;
        var min = o.minimumFractionDigits !== undefined ? o.minimumFractionDigits : o.style === 'currency' ? 2 : 0;
        if (min > max) max = min;
        var s = Math.abs(n).toFixed(max);
        if (s.indexOf('.') >= 0) { var cut = s.length; while (cut > 0 && s[cut - 1] === '0' && s.length - s.indexOf('.') - 1 - (s.length - cut) > min) cut--; s = s.slice(0, cut); if (s[s.length - 1] === '.') s = s.slice(0, -1); }
        var parts = s.split('.');
        if (o.useGrouping !== false) parts[0] = parts[0].replace(/\B(?=(\d{3})+(?!\d))/g, ',');
        s = parts.join('.') + suffix;
        if (o.style === 'percent') s += '%';
        if (o.style === 'currency') s = ({ USD: '$', EUR: '€', GBP: '£', JPY: '¥' }[o.currency] || (o.currency || '') + ' ') + s;
        return (n < 0 && Number(s.replace(/[^0-9.]/g, '')) !== 0 ? '-' : '') + s;
    };
    NumberFormat.prototype.formatToParts = function (n) { return [{ type: 'literal', value: this.format(n) }]; };
    NumberFormat.prototype.resolvedOptions = function () { return resolved(this._o); };
    NumberFormat.supportedLocalesOf = supported;
    function PluralRules(loc, o) { this._o = o || {}; }
    PluralRules.prototype.select = function (n) {
        n = Number(n);
        if (this._o.type === 'ordinal') { var t = n % 10, h = n % 100; return t === 1 && h !== 11 ? 'one' : t === 2 && h !== 12 ? 'two' : t === 3 && h !== 13 ? 'few' : 'other'; }
        return n === 1 ? 'one' : 'other';
    };
    PluralRules.prototype.resolvedOptions = function () { return resolved({ pluralCategories: ['one', 'other'] }); };
    PluralRules.supportedLocalesOf = supported;
    function RelativeTimeFormat(loc, o) { this._o = o || {}; }
    RelativeTimeFormat.prototype.format = function (v, unit) {
        v = Number(v); unit = String(unit).replace(/s$/, '');
        if (this._o.numeric === 'auto') {
            if (v === 0) return unit === 'day' ? 'today' : unit === 'second' ? 'now' : 'this ' + unit;
            if (v === -1) return unit === 'day' ? 'yesterday' : 'last ' + unit;
            if (v === 1) return unit === 'day' ? 'tomorrow' : 'next ' + unit;
        }
        var a = Math.abs(v), w = a + ' ' + unit + (a === 1 ? '' : 's');
        return v < 0 || Object.is(v, -0) ? w + ' ago' : 'in ' + w;
    };
    RelativeTimeFormat.prototype.formatToParts = function (v, u) { return [{ type: 'literal', value: this.format(v, u) }]; };
    RelativeTimeFormat.prototype.resolvedOptions = function () { return resolved(this._o); };
    RelativeTimeFormat.supportedLocalesOf = supported;
    function Collator(loc, o) { this._o = o || {}; var base = this._o.sensitivity === 'base' || this._o.sensitivity === 'accent';
        this.compare = function (a, b) { a = String(a); b = String(b); if (base) { a = a.toLowerCase(); b = b.toLowerCase(); } return a < b ? -1 : a > b ? 1 : 0; }; }
    Collator.prototype.resolvedOptions = function () { return resolved(this._o); };
    Collator.supportedLocalesOf = supported;
    function ListFormat(loc, o) { this._o = o || {}; }
    ListFormat.prototype.format = function (l) {
        l = Array.from(l, String);
        var and = this._o.type === 'disjunction' ? 'or' : 'and';
        return l.length < 3 ? l.join(' ' + and + ' ') : l.slice(0, -1).join(', ') + ', ' + and + ' ' + l[l.length - 1];
    };
    function Segmenter(loc, o) { this._o = o || {}; }
    Segmenter.prototype.segment = function (s) {
        s = String(s);
        var out = [], i = 0, words = this._o.granularity === 'word';
        if (words) s.replace(/\w+|\W/g, function (m, at) { out.push({ segment: m, index: at, input: s, isWordLike: /\w/.test(m) }); });
        else for (var ch of s) { out.push({ segment: ch, index: i, input: s }); i += ch.length; }
        return out;
    };
    function DisplayNames(loc, o) { this._o = o || {}; }
    DisplayNames.prototype.of = function (c) { return String(c); };
    function Locale(tag) { this.baseName = this.language = String(tag || 'en-US').split('-')[0]; this.region = String(tag || '').split('-')[1]; }
    Locale.prototype.toString = function () { return this.baseName; };
    G.Intl = { DateTimeFormat: DateTimeFormat, NumberFormat: NumberFormat, PluralRules: PluralRules, RelativeTimeFormat: RelativeTimeFormat,
               Collator: Collator, ListFormat: ListFormat, Segmenter: Segmenter, DisplayNames: DisplayNames, Locale: Locale,
               getCanonicalLocales: function (l) { return l === undefined ? [] : [].concat(l); }, supportedValuesOf: function () { return []; } };
})();

// Custom elements: class X extends HTMLElement, customElements.define('x-y', X).
// The page's element itself becomes the X (its prototype changes), so a script
// finds the same element in the tree.
var registry = {}, regNames = [], tagOf = new Map(), upgrading = null, upgraded = new WeakSet(), defWaits = {};
var createRaw = doc.createElement;
function HTMLElement() {
    var el = upgrading;
    upgrading = null;
    if (!el) {                                          /* new X() from a script */
        var name = tagOf.get(new.target);
        if (!name) throw new TypeError('Illegal constructor');
        el = createRaw.call(doc, name);
        upgraded.add(el);
    }
    Object.setPrototypeOf(el, new.target.prototype);
    return el;
}
HTMLElement.prototype = P;
G.HTMLElement = kind(HTMLElement, function (x) { return x.nodeType === 1; });
function ceCall(el, name, args) {
    if (typeof el[name] !== 'function') return;
    try { el[name].apply(el, args || []); } catch (e) { console.error(e); }
}
function upgrade(el) {
    if (!el || el.nodeType !== 1 || upgraded.has(el)) return;
    var cls = registry[el.localName];
    if (!cls) return;
    upgraded.add(el);
    upgrading = el;
    try { new cls(); } catch (e) { console.error(e); }
    upgrading = null;
    var oa = cls.observedAttributes;
    if (oa && el.attributeChangedCallback) Array.prototype.forEach.call(oa, function (a) { var v = el.getAttribute(a); if (v !== null) ceCall(el, 'attributeChangedCallback', [a, null, v]); });
    if (el.isConnected) ceCall(el, 'connectedCallback');
}
function customIn(n) {                                  /* n and the custom elements inside it */
    var out = [];
    if (!n || !regNames.length) return out;
    if (n.nodeType === 1 && registry[n.localName]) out.push(n);
    if (n.querySelectorAll) out = out.concat(n.querySelectorAll(regNames.join(',')));
    return out;
}
function connected(n) {
    customIn(n).forEach(function (el) { if (!upgraded.has(el)) upgrade(el); else if (el.isConnected) ceCall(el, 'connectedCallback'); });
}
G.customElements = {
    define: function (name, cls) {
        name = String(name).toLowerCase();
        if (registry[name]) throw new DOMException('"' + name + '" has already been defined', 'NotSupportedError');
        registry[name] = cls; tagOf.set(cls, name); regNames.push(name);
        doc.querySelectorAll(name).forEach(upgrade);
        (defWaits[name] || []).forEach(function (r) { r(cls); });
        delete defWaits[name];
    },
    get: function (n) { return registry[String(n).toLowerCase()]; },
    getName: function (c) { return tagOf.get(c) || null; },
    whenDefined: function (n) {
        n = String(n).toLowerCase();
        return registry[n] ? Promise.resolve(registry[n]) : new Promise(function (r) { (defWaits[n] = defWaits[n] || []).push(r); });
    },
    upgrade: function (root) { customIn(root).forEach(upgrade); }
};
doc.createElement = function (t) {
    var el = createRaw.call(doc, t);
    if (regNames.length && registry[el.localName]) upgrade(el);
    return el;
};
(function () {
    var ap = P.appendChild, ib = P.insertBefore, rc = P.removeChild, rp = P.replaceChild, sa = P.setAttribute, ra = P.removeAttribute;
    function into(parent, c, f) {
        if (!regNames.length) return f();
        var list = c && c.nodeName === '#FRAGMENT' ? kids(c) : [c], r = f();
        if (parent.isConnected) list.forEach(connected);
        return r;
    }
    function gone(c) { if (regNames.length) customIn(c).forEach(function (el) { if (upgraded.has(el)) ceCall(el, 'disconnectedCallback'); }); }
    P.appendChild = function (c) { var self = this; return into(this, c, function () { return ap.call(self, c); }); };
    P.insertBefore = function (c, b) { var self = this; return into(this, c, function () { return ib.call(self, c, b); }); };
    P.removeChild = function (c) { var conn = regNames.length && c && c.isConnected, r = rc.call(this, c); if (conn) gone(c); return r; };
    P.replaceChild = function (c, old) { var self = this, conn = regNames.length && old && old.isConnected; var r = into(this, c, function () { return rp.call(self, c, old); }); if (conn) gone(old); return r; };
    function attrChanged(el, k, old) {
        if (!upgraded.has(el) || typeof el.attributeChangedCallback !== 'function') return;
        var cls = registry[el.localName], oa = cls && cls.observedAttributes;
        k = String(k).toLowerCase();
        if (oa && Array.prototype.indexOf.call(oa, k) >= 0) ceCall(el, 'attributeChangedCallback', [k, old, el.getAttribute(k)]);
    }
    P.setAttribute = function (k, v) { if (!regNames.length) return sa.call(this, k, v); var old = this.getAttribute(k); sa.call(this, k, v); attrChanged(this, k, old); };
    P.removeAttribute = function (k) { if (!regNames.length) return ra.call(this, k); var old = this.getAttribute(k); ra.call(this, k); if (old !== null) attrChanged(this, k, old); };
    var d = Object.getOwnPropertyDescriptor(P, 'innerHTML');
    if (d && d.set) Object.defineProperty(P, 'innerHTML', { get: d.get, configurable: true, set: function (v) {
        d.set.call(this, v);
        if (regNames.length && this.isConnected) kids(this).forEach(connected);
    } });
})();
G.Image = function (w, h) { var i = doc.createElement('img'); if (w) i.setAttribute('width', w); if (h) i.setAttribute('height', h); return i; };
G.DOMParser = function () {};
G.DOMParser.prototype.parseFromString = function (s) { var d = doc.createElement('html'); d.innerHTML = s; return { body: d.querySelector('body') || d, documentElement: d, querySelector: function (q) { return d.querySelector(q); }, querySelectorAll: function (q) { return d.querySelectorAll(q); } }; };

// (Ed10 V5) TextEncoder / TextDecoder (UTF-8)
function TextEncoder() { this.encoding = 'utf-8'; }
TextEncoder.prototype.encode = function (str) {
    str = str === undefined ? '' : String(str);
    var out = [];
    for (var i = 0; i < str.length; i++) {
        var c = str.charCodeAt(i);
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < str.length) { var d = str.charCodeAt(i + 1); if (d >= 0xDC00 && d < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00); i++; } }
        if (c < 0x80) out.push(c);
        else if (c < 0x800) out.push(0xC0 | c >> 6, 0x80 | c & 63);
        else if (c < 0x10000) out.push(0xE0 | c >> 12, 0x80 | c >> 6 & 63, 0x80 | c & 63);
        else out.push(0xF0 | c >> 18, 0x80 | c >> 12 & 63, 0x80 | c >> 6 & 63, 0x80 | c & 63);
    }
    return new Uint8Array(out);
};
TextEncoder.prototype.encodeInto = function (str, dest) { var b = this.encode(str), n = Math.min(b.length, dest.length); dest.set(b.subarray(0, n)); return { read: str.length, written: n }; };
function TextDecoder(label) { this.encoding = 'utf-8'; }
TextDecoder.prototype.decode = function (buf) {
    if (!buf) return '';
    var b = buf instanceof ArrayBuffer ? new Uint8Array(buf) : new Uint8Array(buf.buffer || buf, buf.byteOffset || 0, buf.byteLength === undefined ? buf.length : buf.byteLength);
    var s = '', i = 0;
    while (i < b.length) {
        var c = b[i++], n = 0;
        if (c >= 0xF0 && c < 0xF8) { c &= 7; n = 3; } else if (c >= 0xE0) { c &= 15; n = 2; } else if (c >= 0xC0) { c &= 31; n = 1; } else if (c >= 0x80) c = 0xFFFD;
        while (n-- > 0 && i < b.length) c = (c << 6) | (b[i++] & 63);
        if (c >= 0x10000) { c -= 0x10000; s += String.fromCharCode(0xD800 + (c >> 10), 0xDC00 + (c & 1023)); }
        else s += String.fromCharCode(c);
    }
    return s;
};
G.TextEncoder = TextEncoder; G.TextDecoder = TextDecoder;

// (Ed10 V5) <template>.content: its children, copied into a fragment
var templates = new WeakMap();
Object.defineProperty(P, 'content', { configurable: true, set: function (v) { this.setAttribute('content', String(v)); }, get: function () {
    if (this.tagName !== 'TEMPLATE') { var c = this.getAttribute('content'); return this.tagName === 'META' ? (c === null ? '' : c) : undefined; }
    var f = templates.get(this);
    if (!f) { f = doc.createDocumentFragment(); kids(this).forEach(function (k) { f.appendChild(k.cloneNode(true)); }); templates.set(this, f); }
    return f;
} });

// ---------- The network ----------
function Response(r) {
    this.status = r[0]; this.ok = r[0] >= 200 && r[0] < 300; this.statusText = this.ok ? 'OK' : '';
    this._t = r[1]; this.url = r[3];
    var type = r[2];
    this.headers = new Headers(type ? { 'content-type': type } : undefined);   /* (Ed10 V7: a real Headers) */
}
Response.prototype = {
    text: function () { return Promise.resolve(this._t); },
    json: function () { try { return Promise.resolve(JSON.parse(this._t)); } catch (e) { return Promise.reject(e); } },
    clone: function () { return this; },
    blob: function () { return Promise.resolve({ size: this._t.length, type: '' }); },
    arrayBuffer: function () { return Promise.reject(new TypeError('not supported')); }
};
G.Response = Response;
// (Ed10 V7) Headers and Request, as the fetch API has them (GitHub's scripts make Requests).
function Headers(init) {
    this._m = {};
    if (!init) return;
    var self = this;
    if (init instanceof Headers) init.forEach(function (v, k) { self.append(k, v); });
    else if (Array.isArray(init)) init.forEach(function (kv) { self.append(kv[0], kv[1]); });
    else for (var k in init) this.append(k, init[k]);
}
Headers.prototype = {
    append: function (k, v) { k = String(k).toLowerCase(); this._m[k] = k in this._m ? this._m[k] + ', ' + v : String(v); },
    set: function (k, v) { this._m[String(k).toLowerCase()] = String(v); },
    get: function (k) { k = String(k).toLowerCase(); return k in this._m ? this._m[k] : null; },
    has: function (k) { return String(k).toLowerCase() in this._m; },
    delete: function (k) { delete this._m[String(k).toLowerCase()]; },
    forEach: function (f, t) { for (var k in this._m) f.call(t, this._m[k], k, this); },
    entries: function () { var m = this._m; return Object.keys(m).sort().map(function (k) { return [k, m[k]]; })[Symbol.iterator](); },
    keys: function () { return Object.keys(this._m).sort()[Symbol.iterator](); },
    values: function () { var m = this._m; return Object.keys(m).sort().map(function (k) { return m[k]; })[Symbol.iterator](); }
};
Headers.prototype[Symbol.iterator] = Headers.prototype.entries;
Headers.prototype.constructor = Headers;
G.Headers = Headers;
function Request(input, init) {
    init = init || {};
    var from = input instanceof Request ? input : null;
    this.url = new URL(from ? from.url : String(input), __url()).href;
    this.method = String(init.method || (from ? from.method : 'GET')).toUpperCase();
    this.headers = new Headers(init.headers || (from ? from.headers : undefined));
    this._body = init.body !== undefined ? init.body : from ? from._body : null;
    this.signal = init.signal || (from ? from.signal : new AbortSignal());
    this.credentials = init.credentials || (from ? from.credentials : 'same-origin');
    this.mode = init.mode || (from ? from.mode : 'cors');
    this.cache = init.cache || 'default'; this.redirect = init.redirect || 'follow'; this.referrer = 'about:client';
    this.bodyUsed = false;
}
Request.prototype.clone = function () { return new Request(this); };
Request.prototype.text = function () { return Promise.resolve(this._body == null ? '' : String(this._body)); };
Request.prototype.json = function () { return this.text().then(JSON.parse); };
G.Request = Request;
G.fetch = function (input, init) {
    init = init || {};
    var req = input instanceof Request ? input : null;
    var url = req ? req.url : typeof input === 'string' ? input : (input && input.url) || String(input);
    var method = String(init.method || (req ? req.method : 'GET')).toUpperCase();
    var rawBody = init.body !== undefined ? init.body : req ? req._body : null;
    var body = rawBody === undefined || rawBody === null ? null : rawBody instanceof FormData ? rawBody.toString() : String(rawBody);
    var signal = init.signal || (req ? req.signal : null);
    if (signal && signal.aborted) return Promise.reject(signal.reason || new DOMException('aborted', 'AbortError'));
    return new Promise(function (ok, fail) {
        setTimeout(function () {
            var r = __fetch(url, method, body);
            if (!r || !r[0]) fail(new TypeError('Failed to fetch')); else ok(new Response(r));
        }, 0);
    });
};
function XMLHttpRequest() { this.readyState = 0; this.status = 0; this.responseText = ''; this.response = ''; this.responseType = ''; this._h = {}; }
XMLHttpRequest.prototype = {
    open: function (m, u, async) { this._m = String(m).toUpperCase(); this._u = String(u); this._async = async !== false; this.readyState = 1; },
    setRequestHeader: function (k, v) { this._h[k] = v; },
    getResponseHeader: function (k) { return String(k).toLowerCase() === 'content-type' ? this._type : null; },
    getAllResponseHeaders: function () { return this._type ? 'content-type: ' + this._type + '\r\n' : ''; },
    abort: function () { this._aborted = true; },
    overrideMimeType: function () {},
    send: function (body) {
        var x = this;
        function go() {
            if (x._aborted) return;
            var r = __fetch(x._u, x._m, body === undefined || body === null ? null : String(body));
            x.readyState = 4;
            x.status = r ? r[0] : 0;
            x._type = r ? r[2] : '';
            x.responseURL = r ? r[3] : '';
            x.responseText = r ? r[1] : '';
            if (x.responseType === 'json') { try { x.response = JSON.parse(x.responseText); } catch (e) { x.response = null; } }
            else x.response = x.responseText;
            var ev = new Event('readystatechange');
            if (typeof x.onreadystatechange === 'function') try { x.onreadystatechange(ev); } catch (e) { console.error(String(e)); }
            var t = x.status ? 'load' : 'error';
            if (typeof x['on' + t] === 'function') try { x['on' + t](new Event(t)); } catch (e) { console.error(String(e)); }
            if (typeof x.onloadend === 'function') try { x.onloadend(new Event('loadend')); } catch (e) { console.error(String(e)); }
            fire(x, new Event(t));
        }
        if (this._async) setTimeout(go, 0); else go();
    },
    addEventListener: function (t, f, o) { add(this, t, f, o); },
    removeEventListener: function (t, f) { remove(this, t, f); }
};
XMLHttpRequest.DONE = 4;
G.XMLHttpRequest = XMLHttpRequest;
G.WebSocket = function () { throw new Error('WebSockets are not available in Crimson OS yet'); };
G.Worker = undefined;

// ---------- After the scripts ----------
G.__loaded = function () {
    readyState = 'interactive';
    dispatch(doc, new Event('DOMContentLoaded', { bubbles: true }));
    readyState = 'complete';
    dispatch(doc, new Event('readystatechange'));
    fire(G, new Event('load'));
    G.__pageshow = true;
};
})();
