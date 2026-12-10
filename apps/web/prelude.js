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
        else { try { out.push(v instanceof Error ? String(v) : JSON.stringify(v)); } catch (e) { out.push(String(v)); } }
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
G.performance = { now: function () { return __now(); }, mark: function () {}, measure: function () {}, getEntriesByName: function () { return []; },
                  getEntriesByType: function () { return []; }, timing: {} };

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
['MouseEvent', 'KeyboardEvent', 'InputEvent', 'FocusEvent', 'UIEvent', 'PointerEvent', 'SubmitEvent'].forEach(function (n) {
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
    attributes: function () { var el = this; return this.__attrNames().map(function (k) { return { name: k, value: el.getAttribute(k) }; }); },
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
P.prepend = function () { var s = this, f = this.firstChild; toNodes(arguments).forEach(function (n) { s.insertBefore(n, f); }); };
P.remove = function () { if (this.parentNode) this.parentNode.removeChild(this); };
P.before = function () { var p = this.parentNode, s = this; if (p) toNodes(arguments).forEach(function (n) { p.insertBefore(n, s); }); };
P.after = function () { var p = this.parentNode, nx = this.nextSibling; if (p) toNodes(arguments).forEach(function (n) { p.insertBefore(n, nx); }); };
P.replaceWith = function () { var p = this.parentNode; if (!p) return; this.before.apply(this, arguments); p.removeChild(this); };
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
P.attachShadow = function () { return this; };
P.getRootNode = function () { return doc; };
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
            if (typeof k !== 'string') return undefined;
            return m[camelToKebab(k)] || '';
        },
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

// ---------- Where the page is ----------
function URL(u, base) {
    var b = base !== undefined ? String(base) : __url();
    var s = String(u);
    var abs = /^[a-zA-Z][a-zA-Z0-9+.-]*:/.test(s) ? s : resolve(b, s);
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
G.MutationObserver = function () {};
G.MutationObserver.prototype = { observe: function () {}, disconnect: function () {}, takeRecords: function () { return []; } };
G.ResizeObserver = function () {};
G.ResizeObserver.prototype = { observe: function () {}, unobserve: function () {}, disconnect: function () {} };
G.CSS = { supports: function () { return false; }, escape: function (s) { return String(s).replace(/([^\w-])/g, '\\$1'); } };
G.Node = function () {}; G.Node.prototype = P; G.Node.ELEMENT_NODE = 1; G.Node.TEXT_NODE = 3; G.Node.DOCUMENT_NODE = 9;
G.Element = G.HTMLElement = G.Node;
['HTMLDivElement', 'HTMLAnchorElement', 'HTMLImageElement', 'HTMLInputElement', 'HTMLFormElement', 'HTMLScriptElement',
 'HTMLButtonElement', 'HTMLSelectElement', 'HTMLTextAreaElement', 'HTMLIFrameElement', 'HTMLCanvasElement', 'HTMLVideoElement',
 'SVGElement', 'Text', 'Document', 'DocumentFragment', 'HTMLDocument', 'EventTarget', 'HTMLTemplateElement', 'HTMLLinkElement',
 'HTMLStyleElement', 'HTMLMetaElement', 'HTMLSpanElement', 'HTMLParagraphElement', 'HTMLBodyElement', 'HTMLHeadElement'].forEach(function (n) { G[n] = G.Node; });
G.Image = function (w, h) { var i = doc.createElement('img'); if (w) i.setAttribute('width', w); if (h) i.setAttribute('height', h); return i; };
G.DOMParser = function () {};
G.DOMParser.prototype.parseFromString = function (s) { var d = doc.createElement('html'); d.innerHTML = s; return { body: d.querySelector('body') || d, documentElement: d, querySelector: function (q) { return d.querySelector(q); }, querySelectorAll: function (q) { return d.querySelectorAll(q); } }; };

// ---------- The network ----------
function Response(r) {
    this.status = r[0]; this.ok = r[0] >= 200 && r[0] < 300; this.statusText = this.ok ? 'OK' : '';
    this._t = r[1]; this.url = r[3];
    var type = r[2];
    this.headers = { get: function (k) { return String(k).toLowerCase() === 'content-type' ? type : null; }, has: function (k) { return String(k).toLowerCase() === 'content-type'; }, forEach: function () {} };
}
Response.prototype = {
    text: function () { return Promise.resolve(this._t); },
    json: function () { try { return Promise.resolve(JSON.parse(this._t)); } catch (e) { return Promise.reject(e); } },
    clone: function () { return this; },
    blob: function () { return Promise.resolve({ size: this._t.length, type: '' }); },
    arrayBuffer: function () { return Promise.reject(new TypeError('not supported')); }
};
G.Response = Response;
G.Headers = function (h) { this._h = h || {}; };
G.fetch = function (input, init) {
    init = init || {};
    var url = typeof input === 'string' ? input : (input && input.url) || String(input);
    var method = (init.method || 'GET').toUpperCase(), body = init.body === undefined ? null : String(init.body);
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
