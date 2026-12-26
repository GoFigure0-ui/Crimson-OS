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
Event.prototype.composedPath = function () { return this._path ? this._path.slice() : []; };
Event.prototype.eventPhase = 0;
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
    var l = m[type] = m[type] || [], cap = captures(opts), sig = opts && opts.signal;
    for (var i = 0; i < l.length; i++) if (l[i].fn === fn && l[i].capture === cap) return;   /* (the same one twice counts once) */
    if (sig) { if (sig.aborted) return; sig.addEventListener('abort', function () { remove(target, type, fn, cap); }); }
    l.push({ fn: fn, once: !!(opts && opts.once), capture: cap });
}
function captures(opts) { return opts === true || !!(opts && opts.capture); }
function remove(target, type, fn, opts) {
    var m = listeners.get(target), l = m && m[type], cap = captures(opts);
    if (l) for (var i = 0; i < l.length; i++) if (l[i].fn === fn && l[i].capture === cap) { l.splice(i, 1); break; }
}
function fire(target, ev, capturing) {                 /* capturing: true, false, or left out (an object that isn't in a tree: all) */
    ev.currentTarget = target;
    var m = listeners.get(target), l = m && m[ev.type];
    if (l) {
        l = l.slice();
        for (var i = 0; i < l.length; i++) {
            if (capturing !== undefined && l[i].capture !== capturing) continue;
            if (l[i].once) remove(target, ev.type, l[i].fn, l[i].capture);
            try { if (typeof l[i].fn === 'function') l[i].fn.call(target, ev); else if (l[i].fn && l[i].fn.handleEvent) l[i].fn.handleEvent(ev); }
            catch (e) { console.error(String(e) + (e && e.stack ? '\n' + e.stack : '')); }
            if (ev._now) return;
        }
    }
    if (capturing) return;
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
// (Ed10 V9) el.onclick and the like exist (null) before a page sets them: React asks `'oninput' in document`,
// and without it uses its way for Internet Explorer 9 instead of our input events. (No touch ones: pages take them for a phone.)
var ownHandlers = new WeakMap();
('abort blur beforeinput change click contextmenu dblclick error focus focusin focusout input invalid keydown keypress keyup load mousedown mouseenter mouseleave ' +
 'mousemove mouseout mouseover mouseup reset resize scroll select submit toggle wheel').split(' ').forEach(function (t) {
    var k = 'on' + t;
    Object.defineProperty(P, k, { configurable: true, enumerable: true,
        get: function () {
            var m = ownHandlers.get(this);
            if (m && k in m) return m[k];
            var code = this.nodeType === 1 ? this.getAttribute(k) : null;
            if (code) try { return new Function('event', code); } catch (e) { console.error(String(e)); }
            return null;
        },
        set: function (f) { var m = ownHandlers.get(this); if (!m) { m = {}; ownHandlers.set(this, m); } m[k] = typeof f === 'function' ? f : null; } });
    if (!(k in G)) G[k] = null;
});
function dispatch(target, ev) {
    ev.target = target;
    var path = [], n = target;
    while (n) { path.push(n); n = n.nodeType === 9 ? null : n.parentNode; }
    if (target.nodeType && path[path.length - 1] === doc) path.push(G);
    ev._path = path; ev._stop = ev._now = false;
    // Down to it (capture), then at it, then up again (bubble).
    for (var i = path.length - 1; i >= 0 && !ev._stop; i--) { ev.eventPhase = i ? 1 : 2; fire(path[i], ev, true); }
    for (i = 0; i < path.length && !ev._stop; i++) {
        if (i && !ev.bubbles) break;
        ev.eventPhase = i ? 3 : 2;
        fire(path[i], ev, false);
    }
    ev.eventPhase = 0; ev.currentTarget = null;
    return !ev.defaultPrevented;
}
P.addEventListener = G.addEventListener = function (t, f, o) { add(this === undefined ? G : this, t, f, o); };
P.removeEventListener = G.removeEventListener = function (t, f, o) { remove(this === undefined ? G : this, t, f, o); };
P.dispatchEvent = G.dispatchEvent = function (ev) { return dispatch(this === undefined ? G : this, ev); };
// The Browser: something happened (a click, typing...). true = a script prevented it.
G.__dispatch = function (node, type) {
    var ev = new Event(type, { bubbles: type !== 'focus' && type !== 'blur' && type !== 'load' && type !== 'error', cancelable: true });
    ev.isTrusted = true; ev.button = 0; ev.which = 1;
    dispatch(node, ev);
    return ev.defaultPrevented;
};

// (Ed10 V9) Keys, typing, focus, tick boxes and forms: the order and the
// fields the web's standards give them. The Browser (browser.c) calls
// __key, __input, __focusTo, __click and __send; it only ever does so for
// keys that went to the page, never for its address bar or Find.
function own(name) { return Object.getOwnPropertyDescriptor(P, name); }
var rawValue = own('value'), rawChecked = own('checked');        /* (not el.value: React puts its own on the element, to notice scripts' changes) */
function make(K, type, init, props) {
    var ev = new G[K](type, init);
    ev.isTrusted = true;
    for (var k in props) ev[k] = props[k];
    return ev;
}
function send(node, K, type, bubbles, cancelable, props) {
    var ev = make(K, type, { bubbles: bubbles, cancelable: cancelable }, props);
    dispatch(node, ev);
    return ev.defaultPrevented;
}
function inPage(n) { while (n && n !== doc) n = n.parentNode; return n === doc; }
function blocked(n) { return /^(input|button|select|textarea)$/.test(n.localName) && n.hasAttribute('disabled'); }
var focused = null, valueThen = null, typedIn = false;       /* what has the focus, its text when it got it, typed in since? */
function active() { return focused && inPage(focused) ? focused : null; }
function changedNow() {                                       /* "change": once, for text typed since the focus came */
    var n = focused;
    if (!n || !typedIn) return;
    typedIn = false;
    var v = rawValue.get.call(n);
    if (v === valueThen) return;
    valueThen = v;
    send(n, 'Event', 'change', true, false);
}
G.__focusTo = function (node) {                               /* null: nothing */
    var old = active();
    if (node && (!inPage(node) || blocked(node))) return;
    if (node === old) { __focusHere(node); return; }
    if (old) {
        changedNow();
        if (focused !== old) return;                          /* (a script moved it meanwhile) */
        focused = null;
        send(old, 'FocusEvent', 'blur', false, false, { relatedTarget: node });
        send(old, 'FocusEvent', 'focusout', true, false, { relatedTarget: node });
        if (focused) return;
    }
    focused = node; typedIn = false;
    valueThen = node && /^(input|textarea)$/.test(node.localName) ? rawValue.get.call(node) : null;
    __focusHere(node);
    if (!node) return;
    send(node, 'FocusEvent', 'focus', false, false, { relatedTarget: old });
    if (focused === node) send(node, 'FocusEvent', 'focusin', true, false, { relatedTarget: old });
};
G.__key = function (type, key, code, keyCode, charCode, mods) {
    var press = type === 'keypress';
    return send(active() || doc.body || doc.documentElement, 'KeyboardEvent', type, true, true, {
        key: key, code: code, location: 0, repeat: false, isComposing: false,
        keyCode: press ? charCode : keyCode, which: press ? charCode : keyCode, charCode: press ? charCode : 0,
        shiftKey: !!(mods & 1), ctrlKey: !!(mods & 2), altKey: !!(mods & 4), metaKey: false, view: G, detail: 0
    });
};
G.__input = function (type, inputType, data) {
    var n = active();
    if (!n) return true;
    if (type === 'input') typedIn = true;
    return send(n, 'InputEvent', type, true, type === 'beforeinput', { inputType: inputType, data: data, isComposing: false, view: G, detail: 0 });
};
G.__changeNow = changedNow;                                   /* (Enter in a one-line box) */
function submits(n) {
    var t = (n.getAttribute('type') || '').toLowerCase();
    return n.localName === 'button' ? t !== 'button' && t !== 'reset' : n.localName === 'input' && (t === 'submit' || t === 'image');
}
function sendForm(form, by) {                                 /* the submit event, then the Browser sends it (unless prevented) */
    if (!inPage(form)) return;
    if (!send(form, 'SubmitEvent', 'submit', true, true, { submitter: by || null })) __submitForm(form, by || null);
}
G.__send = sendForm;
// A click and what it does. A tick box changes before "click" and changes back if that's prevented.
// true = nothing left for the Browser to do.
function clicked(n, at, trusted) {
    if (blocked(n)) return true;
    var t = n.localName === 'input' ? (n.getAttribute('type') || '').toLowerCase() : '', tick = t === 'checkbox' || t === 'radio', was, other = null;
    if (tick) {
        was = rawChecked.get.call(n);
        if (t === 'radio') {
            var name = n.getAttribute('name'), all = name ? (n.form || doc).querySelectorAll('input') : [];
            for (var i = 0; i < all.length; i++) if (all[i] !== n && all[i].getAttribute('name') === name && (all[i].getAttribute('type') || '').toLowerCase() === 'radio' && rawChecked.get.call(all[i])) { other = all[i]; rawChecked.set.call(other, false); }
        }
        rawChecked.set.call(n, t === 'radio' ? true : !was);
    }
    var stop = send(at, 'MouseEvent', 'click', true, true, { isTrusted: trusted, button: 0, buttons: 0, which: 1, detail: 1, view: G, shiftKey: false, ctrlKey: false, altKey: false, metaKey: false });
    if (tick) {
        if (stop) { rawChecked.set.call(n, was); if (other) rawChecked.set.call(other, true); }
        else if (rawChecked.get.call(n) !== was) { send(n, 'Event', 'input', true, false); send(n, 'Event', 'change', true, false); }
        return true;
    }
    if (stop) return true;
    var pop = n.getAttribute('popovertarget'), po = pop && doc.getElementById(pop), how = n.getAttribute('popovertargetaction');
    if (po) { po.togglePopover(how === 'show' ? true : how === 'hide' ? false : undefined); return true; }
    if (submits(n)) { if (n.form) sendForm(n.form, n); return true; }
    return false;
}
G.__click = function (n, at) { return clicked(n, at || n, true); };

// ---------- Nodes ----------
P.ELEMENT_NODE = 1; P.TEXT_NODE = 3; P.COMMENT_NODE = 8; P.DOCUMENT_NODE = 9;
function kids(n) { var a = [], c = n.firstChild; while (c) { a.push(c); c = c.nextSibling; } return a; }
// The standard's live lists (see js.c): they follow the page as it changes.
function listProto(o) {
    Object.defineProperty(o, 'length', { get: function () { return __liveLength(this); }, configurable: true, enumerable: true });
    Object.defineProperty(o, Symbol.iterator, { value: Array.prototype.values, configurable: true, writable: true });
    o.item = function (i) { return this[i >>> 0] || null; };
    return o;
}
function HTMLCollection() { throw new TypeError('Illegal constructor'); }
listProto(HTMLCollection.prototype).namedItem = function (k) { k = String(k); for (var i = 0; k && i < this.length; i++) if (this[i].getAttribute('id') === k || this[i].getAttribute('name') === k) return this[i]; return null; };
function NodeList() { throw new TypeError('Illegal constructor'); }
listProto(NodeList.prototype);
['forEach', 'entries', 'keys', 'values'].forEach(function (k) { NodeList.prototype[k] = Array.prototype[k]; });
var lives = [new WeakMap(), new WeakMap()];                 /* (el.children is always the same object) */
function liveOf(n, kind) {
    var l = lives[kind].get(n);
    if (!l) { l = __live(n, kind, '', kind ? NodeList.prototype : HTMLCollection.prototype); lives[kind].set(n, l); }
    return l;
}
function defs(o, props) { for (var k in props) Object.defineProperty(o, k, { get: props[k], configurable: true }); }
// (Ed10 V9) A picture: has it loaded, and how big is it really?
function pictureOf(n, i) { return n.nodeType === 1 && n.localName === 'img' ? __picture(n)[i] : undefined; }
['complete', 'naturalWidth', 'naturalHeight'].forEach(function (k, j) {
    Object.defineProperty(P, k, { configurable: true, get: function () { return pictureOf(this, j); },
        set: function (v) { if (this.localName !== 'img') Object.defineProperty(this, k, { value: v, writable: true, enumerable: true, configurable: true }); } });
});
P.decode = function () { return Promise.resolve(); };
defs(P, {
    childNodes: function () { return liveOf(this, 1); },
    children: function () { return liveOf(this, 0); },
    firstElementChild: function () { var c = this.firstChild; while (c && c.nodeType !== 1) c = c.nextSibling; return c; },
    lastElementChild: function () { var c = this.lastChild; while (c && c.nodeType !== 1) c = c.previousSibling; return c; },
    nextElementSibling: function () { var c = this.nextSibling; while (c && c.nodeType !== 1) c = c.nextSibling; return c; },
    previousElementSibling: function () { var c = this.previousSibling; while (c && c.nodeType !== 1) c = c.previousSibling; return c; },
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
    scrollHeight: function () { var r = this.getBoundingClientRect(); return Math.max(r.height, r.__h); },
    scrollWidth: function () { var r = this.getBoundingClientRect(); return Math.max(r.width, r.__w); },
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
P.getElementsByTagName = function (t) { return __live(this, 2, String(t).toLowerCase(), HTMLCollection.prototype); };
P.getElementsByClassName = function (c) { return __live(this, 3, String(c), HTMLCollection.prototype); };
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
P.click = function () { if (this.nodeType === 1) clicked(this, this, false); };
// (Ed10 V9) Popovers: hidden until shown (:popover-open looks at the attribute).
P.showPopover = function () {
    if (this.hasAttribute('-popover-open')) return;
    dispatch(this, Object.assign(new G.Event('beforetoggle'), { oldState: 'closed', newState: 'open' }));
    this.setAttribute('-popover-open', '');
    dispatch(this, Object.assign(new G.Event('toggle'), { oldState: 'closed', newState: 'open' }));
};
P.hidePopover = function () {
    if (!this.hasAttribute('-popover-open')) return;
    dispatch(this, Object.assign(new G.Event('beforetoggle'), { oldState: 'open', newState: 'closed' }));
    this.removeAttribute('-popover-open');
    dispatch(this, Object.assign(new G.Event('toggle'), { oldState: 'open', newState: 'closed' }));
};
P.togglePopover = function (on) {
    var open = this.hasAttribute('-popover-open');
    if (on === undefined ? !open : on) this.showPopover(); else this.hidePopover();
    return this.hasAttribute('-popover-open');
};
var typing = /^(text|search|email|url|tel|number|password|)$/;
function typable(n) { return n.localName === 'textarea' || (n.localName === 'input' && typing.test((n.getAttribute('type') || '').toLowerCase())); }
function focusable(n) {
    if (n.nodeType !== 1 || blocked(n)) return false;
    var t = n.localName;
    return t === 'button' || t === 'select' || t === 'textarea' || (t === 'input' && n.getAttribute('type') !== 'hidden') || (t === 'a' && n.hasAttribute('href')) || t === 'summary' || n.hasAttribute('tabindex');
}
P.focus = function () { if (focusable(this)) G.__focusTo(this); };
P.blur = function () { if (active() === this) G.__focusTo(null); };
P.scrollIntoView = P.select = P.setSelectionRange = P.setRangeText = function () {};
// (the caret is always at the end of the text, for now)
['selectionStart', 'selectionEnd'].forEach(function (k) {
    Object.defineProperty(P, k, { configurable: true, get: function () { return typable(this) ? rawValue.get.call(this).length : null; }, set: function () {} });
});
P.submit = function () { if (this.localName === 'form' && inPage(this)) __submitForm(this, null); };          /* (no event: the standard says so) */
P.requestSubmit = function (by) {
    if (by !== undefined && by !== null) {
        if (!submits(by)) throw new TypeError('the submitter is not a submit button');
        if (by.form !== this) throw new DOMException('the submitter is not in this form', 'NotFoundError');
    }
    sendForm(this, by);
};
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
// (Ed10 V9) el.animate(): nothing moves here, but it takes its time and says when it's over, as a page may wait for
// that (CNN's cards show the next one's chart once it has slid in). With fill: "forwards" its last look stays, in
// the element's style="", until it's cancelled.
var fills = new WeakMap(), moving = [], movingMost = 64;
function frameName(k) { return k.slice(0, 2) === '--' ? k : k === 'cssOffset' ? 'offset' : camelToKebab(k); }
// The look at a keyframe: the first one or the last.
function frameLook(frames, last) {
    var o = {}, k;
    if (Array.isArray(frames)) {
        var f = frames[last ? frames.length - 1 : 0];
        if (!f || (!last && frames.length === 1)) return o;                       // (one alone is the last)
        for (k in f) if (k !== 'offset' && k !== 'easing' && k !== 'composite' && f[k] !== undefined && f[k] !== null) o[frameName(k)] = String(f[k]);
    } else for (k in frames) if (k !== 'offset' && k !== 'easing' && k !== 'composite') {
        var v = frames[k];
        if (Array.isArray(v)) { if (last ? v.length : v.length > 1) o[frameName(k)] = String(v[last ? v.length - 1 : 0]); }
        else if (last && v !== undefined && v !== null) o[frameName(k)] = String(v);
    }
    return o;
}
// An element's style with what its finished animations leave on it, the later made over the earlier. What the page
// itself has written since stays.
function refill(el) {
    var f = fills.get(el), want = {}, p;
    if (!f) return;
    for (p in f.now) if (el.style.getPropertyValue(p) !== f.now[p]) { f.list.forEach(function (a) { a._not[p] = true; }); delete f.now[p]; delete f.was[p]; }
    f.list.forEach(function (a) { var e = a._end(); for (var q in e) if (!a._not[q]) want[q] = e[q]; });
    for (p in want) {
        if (!(p in f.now)) f.was[p] = el.style.getPropertyValue(p);
        if (f.set[p] !== want[p] || !(p in f.now)) { el.style.setProperty(p, want[p]); f.now[p] = el.style.getPropertyValue(p); f.set[p] = want[p]; }
    }
    for (p in f.now) if (!(p in want)) {
        if (f.was[p]) el.style.setProperty(p, f.was[p]); else el.style.removeProperty(p);
        delete f.now[p]; delete f.was[p]; delete f.set[p];
    }
    if (!f.list.length) { fills.delete(el); if (f.bare && !el.getAttribute('style')) el.removeAttribute('style'); }
}
function KeyframeEffect(el, frames, o) {
    this.target = el || null; this._frames = frames || []; this._t = typeof o === 'number' ? { duration: o } : Object.assign({}, o);
    this.composite = this._t.composite || 'replace'; this.pseudoElement = this._t.pseudoElement || null;
}
KeyframeEffect.prototype = {
    getTiming: function () { return Object.assign({ delay: 0, direction: 'normal', duration: 'auto', easing: 'linear', endDelay: 0, fill: 'auto', iterationStart: 0, iterations: 1 }, this._t); },
    getComputedTiming: function () { var t = this.getTiming(), a = this._active(); return Object.assign(t, { activeDuration: a, endTime: this._ms(), duration: +t.duration || 0 }); },
    updateTiming: function (n) { Object.assign(this._t, n); },
    getKeyframes: function () { return Array.isArray(this._frames) ? this._frames.slice() : [frameLook(this._frames, false), frameLook(this._frames, true)]; },
    setKeyframes: function (f) { this._frames = f || []; },
    _active: function () { var d = +this._t.duration || 0, n = this._t.iterations === undefined ? 1 : +this._t.iterations || 0; return d && n ? d * n : 0; },
    _ms: function () { return Math.max(0, (+this._t.delay || 0) + this._active() + (+this._t.endDelay || 0)); }
};
G.KeyframeEffect = KeyframeEffect;
function Animation(effect) {
    this.effect = effect || null; this.id = effect && effect._t && effect._t.id || ''; this.timeline = doc.timeline || null;
    this.playState = 'idle'; this.pending = false; this.replaceState = 'active'; this.onfinish = this.oncancel = this.onremove = null;
    this._rate = 1; this._at = null; this._not = {};
    this.ready = Promise.resolve(this);
    this._promise();
}
Animation.prototype = {
    _promise: function () { var a = this; a._told = false; a.finished = new Promise(function (yes, no) { a._yes = yes; a._no = no; }); a.finished.catch(function () {}); },
    _ms: function () { return this.effect ? this.effect._ms() : 0; },
    _now: function () { return this.playState === 'running' ? this._at + (__now() - this._from) * this._rate : this._at; },
    _go: function () {                                       // from _at on
        var a = this, left = a._rate > 0 ? (a._ms() - a._at) / a._rate : a._rate < 0 ? a._at / -a._rate : Infinity;
        clearTimeout(a._timer); a._timer = 0;
        a._from = __now(); a.playState = 'running';
        if (moving.indexOf(a) < 0) {
            if (moving.length >= movingMost) {               // (those of elements that are gone, with nothing more to say)
                moving = moving.filter(function (m) { return m._timer || (m.effect && m.effect.target && m.effect.target.isConnected); });
                movingMost = Math.max(64, moving.length * 2);
            }
            moving.push(a);
        }
        if (left < Infinity) a._timer = setTimeout(function () { a._over(); }, Math.max(0, left));
    },
    _drop: function () { var i = moving.indexOf(this); if (i >= 0) moving.splice(i, 1); },
    _say: function (what) {
        var a = this, at = a._at;
        setTimeout(function () { var ev = new Event(what); ev.currentTime = at; ev.animation = a; ev.target = a; fire(a, ev); }, 0);
    },
    // the look it leaves: none unless it's filled that way
    _end: function () {
        if (!this.effect) return {};
        var t = this.effect._t, fill = t.fill, back = this._rate < 0, d = t.direction || 'normal', n = t.iterations === undefined ? 1 : +t.iterations;
        if (!(fill === 'both' || fill === (back ? 'backwards' : 'forwards'))) return {};
        var i = back ? 0 : Math.max(0, Math.ceil(n) - 1), turned = d === 'reverse' || (d === 'alternate' && i % 2) || (d === 'alternate-reverse' && !(i % 2));
        return frameLook(this.effect._frames, !!(back ? turned : !turned));
    },
    _filled: function (on) {                                   // its look is to be there, or not
        var el = this.effect && this.effect.target, f = el && fills.get(el), i = f ? f.list.indexOf(this) : -1, a = this;
        if (on) {
            var mine = Object.keys(a._end());
            if (!el || !el.style || !mine.length) return false;
            if (!f) fills.set(el, f = { was: {}, now: {}, set: {}, list: [], bare: el.getAttribute('style') === null });
            if (i < 0) {
                a._not = {};
                for (i = f.list.length; i > 0 && f.list[i - 1]._made > a._made; i--) {}
                f.list.splice(i, 0, a);
                // (those before it that show nowhere any more are let go)
                f.list.slice(0, i).forEach(function (b) {
                    if (Object.keys(b._end()).every(function (p) { return mine.indexOf(p) >= 0; })) { f.list.splice(f.list.indexOf(b), 1); b._drop(); b.replaceState = 'removed'; }
                });
            }
        } else if (i >= 0) f.list.splice(i, 1); else return false;
        refill(el);
        return true;
    },
    _over: function () {
        clearTimeout(this._timer); this._timer = 0;
        this._at = this._rate < 0 ? 0 : this._ms();
        this.playState = 'finished';
        if (!this._filled(true)) this._drop();
        this._told = true; this._yes(this);
        this._say('finish');
    },
    get currentTime() { return this._now(); },
    set currentTime(v) {
        if (v === null || v === undefined) return;
        var was = this.playState;
        this._at = +v;
        if (was === 'idle') { this.playState = 'paused'; return; }
        if (was === 'finished') { this._filled(false); if (this._told) this._promise(); }
        if (was !== 'paused') this._go();
    },
    get startTime() { return this.playState === 'running' ? this._from - this._at / this._rate : null; }, set startTime(v) {},
    get playbackRate() { return this._rate; },
    set playbackRate(r) { this._at = this._now(); this._rate = +r; if (this.playState === 'running') this._go(); },
    updatePlaybackRate: function (r) { this.playbackRate = r; },
    commitStyles: function () {                              // (for good: cancel() doesn't take it back)
        var el = this.effect && this.effect.target, e, f, p;
        if (!el || !el.style) return;
        e = this.playState === 'finished' ? this._end() : frameLook(this.effect._frames, true);
        f = fills.get(el);
        for (p in e) if (f && p in f.now) f.was[p] = e[p]; else el.style.setProperty(p, e[p]);
        if (f) f.bare = false;
    },
    finish: function () {
        if (!this._rate || (this._rate > 0 && this._ms() === Infinity)) throw new DOMException('it never ends', 'InvalidStateError');
        if (this.playState !== 'finished') this._over();
    },
    cancel: function () {
        if (this.playState === 'idle') return;
        clearTimeout(this._timer); this._timer = 0;
        this.playState = 'idle'; this._at = null;
        this._drop(); this._filled(false);
        if (!this._told) this._no(new DOMException('cancelled', 'AbortError'));
        this._promise();
        this._say('cancel');
    },
    pause: function () { if (this.playState === 'idle') this._at = 0; else this._at = this._now(); if (this.playState === 'finished') this._filled(false); clearTimeout(this._timer); this._timer = 0; this.playState = 'paused'; if (moving.indexOf(this) < 0) moving.push(this); },
    play: function () {
        var ms = this._ms(), at = this._now();
        if (this.playState === 'finished') this._filled(false);
        if (this._told) this._promise();
        if (this._rate >= 0) { if (at === null || at < 0 || at >= ms) at = 0; }
        else if (at === null || at <= 0 || at > ms) { if (ms === Infinity) throw new DOMException('it has no end to start from', 'InvalidStateError'); at = ms; }
        this._at = at;
        this._go();
    },
    reverse: function () { this._at = this._now(); this._rate = -this._rate; if (this.playState === 'running') this._from = __now(); this.play(); },
    persist: function () { this.replaceState = 'persisted'; },
    addEventListener: function (t, fn, o) { add(this, t, fn, o); }, removeEventListener: function (t, fn, o) { remove(this, t, fn, o); },
    dispatchEvent: function (ev) { ev.target = this; fire(this, ev); return !ev.defaultPrevented; }
};
G.Animation = Animation;
var animationsMade = 0;
P.animate = function (frames, o) {
    var a = new Animation(new KeyframeEffect(this, frames, o));
    a._made = ++animationsMade;
    a.play();
    return a;
};
P.getAnimations = function (o) { var n = this; return moving.filter(function (a) { var e = a.effect && a.effect.target; return e && (e === n || (o && o.subtree && n.contains(e))); }); };
doc.getAnimations = function () { return moving.slice(); };
P.scrollTo = P.scroll = P.scrollBy = function () {};

// el.style: reads and writes the style="" attribute
function camelToKebab(k) { return k === 'cssFloat' ? 'float' : k.replace(/[A-Z]/g, function (c) { return '-' + c.toLowerCase(); }); }
function parseStyle(s) {
    var m = {};
    s = s || '';
    // (Ed10 V9: a ";" in quotes or brackets, url(data:...;base64,...), isn't an end; and --names keep their capitals)
    (/["'(]/.test(s) ? s.match(/(?:"(?:[^"\\]|\\.)*"|'(?:[^'\\]|\\.)*'|\((?:"(?:[^"\\]|\\.)*"|'(?:[^'\\]|\\.)*'|\([^()]*\)|[^()"'])*\)|[^;])+/g) || [] : s.split(';')).forEach(function (d) {
        var i = d.indexOf(':'), k = d.slice(0, i).trim();
        if (i > 0 && k) m[k.slice(0, 2) === '--' ? k : k.toLowerCase()] = d.slice(i + 1).trim();
    });
    return m;
}
function plainValue(v) { return (v || '').replace(/\s*!\s*important$/i, ''); }
function writeStyle(el, m) { var out = []; for (var k in m) if (m[k] !== '' && m[k] != null) out.push(k + ': ' + m[k]); el.setAttribute('style', out.join('; ')); }
function styleOf(el) {
    return new Proxy({}, {
        get: function (t, k) {
            var m = parseStyle(el.getAttribute('style'));
            if (k === 'cssText') return el.getAttribute('style') || '';
            if (k === 'setProperty') return function (p, v, how) { var m2 = parseStyle(el.getAttribute('style')); m2[p] = v === null || v === undefined || v === '' ? '' : String(v) + (String(how).toLowerCase() === 'important' ? ' !important' : ''); writeStyle(el, m2); };
            if (k === 'removeProperty') return function (p) { var m2 = parseStyle(el.getAttribute('style')); var o = m2[p]; if (o === undefined) return ''; delete m2[p]; writeStyle(el, m2); return plainValue(o); };
            if (k === 'getPropertyValue') return function (p) { return plainValue(parseStyle(el.getAttribute('style'))[p]); };
            if (k === 'getPropertyPriority') return function (p) { return /!\s*important$/i.test(parseStyle(el.getAttribute('style'))[p] || '') ? 'important' : ''; };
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
    head: function () {                                     /* (Ed10 V9: a page without one has one all the same) */
        var h = doc.querySelector('head'), top = doc.documentElement;
        if (!h && top && top.localName === 'html') { h = doc.createElement('head'); top.insertBefore(h, top.firstChild); }
        return h;
    },
    currentScript: function () { return G.__currentScript || null; },
    forms: function () { return doc.querySelectorAll('form'); },
    images: function () { return doc.querySelectorAll('img'); },
    links: function () { return doc.querySelectorAll('a[href]'); },
    scripts: function () { return doc.querySelectorAll('script'); },
    activeElement: function () { return active() || doc.body; },
    defaultView: function () { return G; },
    URL: function () { return __url(); },
    documentURI: function () { return __url(); },
    domain: function () { return location.hostname; },
    referrer: function () { return ''; },
    characterSet: function () { return 'UTF-8'; },
    compatMode: function () { return 'CSS1Compat'; },
    visibilityState: function () { return 'visible'; },
    hidden: function () { return false; },
    fonts: function () { return fontSet; }
});
// document.fonts: an empty FontFaceSet that's always ready (one object, and an event target like any other)
var fontSet = { status: 'loaded', size: 0, onloading: null, onloadingdone: null, onloadingerror: null,
    load: function () { return Promise.resolve([]); }, check: function () { return true; },
    add: function () { return fontSet; }, delete: function () { return false; }, clear: function () {}, has: function () { return false; },
    forEach: function () {}, values: function () { return [][Symbol.iterator](); },
    addEventListener: P.addEventListener, removeEventListener: P.removeEventListener, dispatchEvent: P.dispatchEvent };
fontSet[Symbol.iterator] = fontSet.values;
fontSet.ready = Promise.resolve(fontSet);
var readyState = 'loading';
Object.defineProperty(doc, 'readyState', { get: function () { return readyState; } });
Object.defineProperty(doc, 'title', {
    get: function () { var t = doc.querySelector('title'); return t ? t.textContent.trim() : ''; },
    set: function (v) { var t = doc.querySelector('title'); if (!t) { t = doc.createElement('title'); (doc.head || doc.documentElement).appendChild(t); } t.textContent = v; }
});
Object.defineProperty(doc, 'cookie', { get: function () { return __cookie(); }, set: function (v) { __cookie(String(v)); } });
doc.createDocumentFragment = function () { return doc.createElement('#fragment'); };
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
// (Ed10 V9) A media query's answer is the window's as it is now, and its listeners hear when it changes.
var queries = [];
function MediaQueryList(q) { this.media = q; this._on = null; }
function heard(m) { if (queries.indexOf(m) < 0) { m._was = __media(m.media); queries.push(m); } }
MediaQueryList.prototype = {
    get matches() { return __media(this.media); },
    get onchange() { return this._on; },
    set onchange(f) { this._on = typeof f === 'function' ? f : null; if (this._on) heard(this); },
    addEventListener: function (t, fn, o) { add(this, t, fn, o); heard(this); },
    removeEventListener: function (t, fn, o) {
        remove(this, t, fn, o);
        var m = listeners.get(this), i = queries.indexOf(this);
        if (i >= 0 && !this._on && !(m && m.change && m.change.length)) queries.splice(i, 1);
    },
    addListener: function (fn) { this.addEventListener('change', fn); },
    removeListener: function (fn) { this.removeEventListener('change', fn); },
    dispatchEvent: function (ev) { fire(this, ev); return true; }
};
G.MediaQueryList = MediaQueryList;
G.matchMedia = function (q) { return new MediaQueryList(String(q)); };
// The window's size changed.
G.__resized = function () {
    queries.slice().forEach(function (m) {
        var is = __media(m.media);
        if (is === m._was) return;
        m._was = is;
        var ev = new Event('change');
        ev.matches = is; ev.media = m.media;
        fire(m, ev);
    });
    fire(G, new Event('resize'));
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
            if (this.nodeType === 3 || this.nodeType === 8) { var old = this.data; d.set.call(this, v); mutated(this, { type: 'characterData', oldValue: old }); return; }
            var gone = kids(this); d.set.call(this, v);
            mutated(this, { type: 'childList', addedNodes: kids(this), removedNodes: gone });
        } });
    });
})();
// (Ed10 V9) ResizeObserver, for real: once the page is laid out (__measured), those whose elements have another size
// than they last heard are told (the first time, always).
var sizers = [], sizing = false;
function ResizeObserver(cb) { this._cb = cb; this._on = []; }
ResizeObserver.prototype = {
    observe: function (el) {
        if (!el || el.nodeType !== 1) throw new TypeError('not an element');
        for (var i = 0; i < this._on.length; i++) if (this._on[i].el === el) return;
        this._on.push({ el: el, w: -1, h: -1 });
        if (sizers.indexOf(this) < 0) sizers.push(this);
        if (!sizing) { sizing = true; setTimeout(G.__measured, 0); }
    },
    unobserve: function (el) { this._on = this._on.filter(function (o) { return o.el !== el; }); },
    disconnect: function () { this._on = []; var i = sizers.indexOf(this); if (i >= 0) sizers.splice(i, 1); }
};
G.ResizeObserver = ResizeObserver;
G.__measured = function () {
    sizing = false;
    if (!sizers.length) return;
    var tell = [];
    sizers.forEach(function (s) {
        var list = [];
        s._on.forEach(function (o) {
            var r = o.el.getBoundingClientRect(), w = r.__cw, h = r.__ch;      /* (inside its border and padding) */
            if (o.w === w && o.h === h) return;
            o.w = w; o.h = h;
            var size = [{ inlineSize: w, blockSize: h }];
            list.push({ target: o.el, contentRect: { x: 0, y: 0, left: 0, top: 0, width: w, height: h, right: w, bottom: h }, contentBoxSize: size, borderBoxSize: [{ inlineSize: r.width, blockSize: r.height }], devicePixelContentBoxSize: size });
        });
        if (list.length) tell.push([s, list]);
    });
    tell.forEach(function (t) { try { t[0]._cb.call(t[0], t[1], t[0]); } catch (e) { console.error(String(e) + (e && e.stack ? '\n' + e.stack : '')); } });
};
G.CSS = { supports: function () { return false; }, escape: function (s) { return String(s).replace(/([^\w-])/g, '\\$1'); } };
G.Node = function () {}; G.Node.prototype = P; G.Node.ELEMENT_NODE = 1; G.Node.TEXT_NODE = 3; G.Node.COMMENT_NODE = 8; G.Node.DOCUMENT_NODE = 9;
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
iface('CharacterData', function (x) { return x.nodeType === 3 || x.nodeType === 8; });
iface('Comment', function (x) { return x.nodeType === 8; });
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
// (Ed10 V9) el.constructor: its kind, whose prototype has `value` and `checked` (React looks for them there)
var kindOf = {};
for (kname in HTML_KINDS) HTML_KINDS[kname].split(' ').forEach(function (t) { if (t && kname !== 'HTMLMediaElement') kindOf[t] = G[kname]; });
Object.defineProperty(P, 'constructor', { configurable: true, get: function () {
    var t; try { t = this.nodeType; } catch (e) { return G.Node; }              /* (the prototype itself) */
    return t === 1 ? kindOf[this.localName] || G.HTMLElement : t === 3 ? G.Text : t === 8 ? G.Comment : G.HTMLDocument;
}, set: function (v) { Object.defineProperty(this, 'constructor', { value: v, writable: true, configurable: true }); } });

// ---------- (Ed10 V5) More of the web's API ----------
// EventTarget for objects that aren't nodes (and classes extending it).
function EventTarget() {}
EventTarget.prototype.addEventListener = function (t, f, o) { add(this, t, f, o); };
EventTarget.prototype.removeEventListener = function (t, f, o) { remove(this, t, f, o); };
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
G.NodeList = NodeList; G.HTMLCollection = HTMLCollection;
// (querySelectorAll's answer is still an array: it doesn't change with the page, as the standard says.)
Object.defineProperty(NodeList, Symbol.hasInstance, { configurable: true, value: function (x) { return Array.isArray(x) || Function.prototype[Symbol.hasInstance].call(this, x); } });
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
    function Collator(loc, o) { this._o = o || {}; var how = __collate(this._o);
        this.compare = function (a, b) { return __collate(a, b, how); }; }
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
    function Locale(tag, o) {
        var p = String(tag || 'en-US').split(/[-_]/);
        this.language = (o && o.language) || p.shift().toLowerCase();
        this.script = (o && o.script) || (/^[a-z]{4}$/i.test(p[0]) ? (p[0].charAt(0).toUpperCase() + p.shift().slice(1).toLowerCase()) : undefined);
        this.region = (o && o.region) || (/^([a-z]{2}|\d{3})$/i.test(p[0]) ? p[0].toUpperCase() : undefined);
        this.baseName = [this.language, this.script, this.region].filter(Boolean).join('-');
    }
    var SCRIPTS = { ar: 'Arab', fa: 'Arab', ur: 'Arab', ps: 'Arab', he: 'Hebr', yi: 'Hebr', ru: 'Cyrl', uk: 'Cyrl', bg: 'Cyrl', el: 'Grek', ja: 'Jpan', ko: 'Kore', zh: 'Hans', hi: 'Deva', th: 'Thai' };
    Locale.prototype.toString = function () { return this.baseName; };
    Locale.prototype.maximize = function () { return new Locale(this.baseName, { script: this.script || SCRIPTS[this.language] || 'Latn', region: this.region || (this.language === 'en' ? 'US' : undefined) }); };
    Locale.prototype.minimize = function () { return new Locale(this.language); };
    Locale.prototype.getTextInfo = function () { var s = this.script || SCRIPTS[this.language]; return { direction: s === 'Arab' || s === 'Hebr' ? 'rtl' : 'ltr' }; };
    Object.defineProperty(Locale.prototype, 'textInfo', { get: function () { return this.getTextInfo(); }, configurable: true });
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
    this.type = r[4] ? 'opaque' : 'basic'; this.redirected = false; this.bodyUsed = false;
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
function headerName(k) { k = String(k); if (!/^[!#$%&'*+.^_`|~0-9A-Za-z-]+$/.test(k)) throw new TypeError('Invalid header name'); return k.toLowerCase(); }   // (Ed10 V9)
function headerValue(v) { v = String(v).replace(/^[ \t\r\n]+|[ \t\r\n]+$/g, ''); if (/[\r\n\0]/.test(v)) throw new TypeError('Invalid header value'); return v; }
function Headers(init) {
    this._m = Object.create(null);
    if (!init) return;
    var self = this;
    if (init instanceof Headers) init.forEach(function (v, k) { self.append(k, v); });
    else if (Array.isArray(init)) init.forEach(function (kv) { self.append(kv[0], kv[1]); });
    else Object.keys(init).forEach(function (k) { self.append(k, init[k]); });   // (Ed10 V9: its own only: a page may have added to Object.prototype)
}
Headers.prototype = {
    append: function (k, v) { k = headerName(k); v = headerValue(v); this._m[k] = k in this._m ? this._m[k] + ', ' + v : v; },
    set: function (k, v) { this._m[headerName(k)] = headerValue(v); },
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
G.fetch = function (input, init) { try { return fetch_(input, init); } catch (e) { return Promise.reject(e); } };   // (Ed10 V9: it never throws, it refuses)
function fetch_(input, init) {
    init = init || {};
    var req = input instanceof Request ? input : null;
    var url = req ? req.url : typeof input === 'string' ? input : (input && input.url) || String(input);
    var method = String(init.method || (req ? req.method : 'GET')).toUpperCase();
    var rawBody = init.body !== undefined ? init.body : req ? req._body : null;
    var body = rawBody === undefined || rawBody === null ? null : rawBody instanceof FormData ? rawBody.toString() : String(rawBody);
    var lines = '';
    var hs = new Headers(init.headers || (req ? req.headers : undefined));                                                     // (Ed10 V9)
    if ((rawBody instanceof FormData || rawBody instanceof URLSearchParams) && !hs.has('content-type')) hs.set('content-type', 'application/x-www-form-urlencoded;charset=UTF-8');
    hs.forEach(function (v, k) { lines += k + ': ' + v + '\n'; });
    var mode = init.mode || (req ? req.mode : ''), how = ((init.credentials || (req ? req.credentials : '')) === 'include' ? 1 : 0) | (mode === 'no-cors' ? 2 : mode === 'same-origin' ? 4 : 0);   // (Ed10 V9)
    var signal = init.signal || (req ? req.signal : null);
    if (signal && signal.aborted) return Promise.reject(signal.reason || new DOMException('aborted', 'AbortError'));
    return new Promise(function (ok, fail) {
        setTimeout(function () {
            var r = __fetch(url, method, body, lines, how);
            if (!r || (!r[0] && !r[4])) fail(new TypeError('Failed to fetch')); else ok(new Response(r));
        }, 0);
    });
}
function XMLHttpRequest() { this.readyState = 0; this.status = 0; this.responseText = ''; this.response = ''; this.responseType = ''; this._h = {}; }
XMLHttpRequest.prototype = {
    open: function (m, u, async) { this._m = String(m).toUpperCase(); this._u = String(u); this._async = async !== false; this.readyState = 1; this._h = {}; this._aborted = false; },
    setRequestHeader: function (k, v) { var h = new Headers(this._h); h.append(k, v); this._h = h._m; },
    getResponseHeader: function (k) { return String(k).toLowerCase() === 'content-type' ? this._type : null; },
    getAllResponseHeaders: function () { return this._type ? 'content-type: ' + this._type + '\r\n' : ''; },
    abort: function () { this._aborted = true; },
    overrideMimeType: function () {},
    send: function (body) {
        var x = this;
        function go() {
            if (x._aborted) return;
            var lines = '';
            if ((body instanceof FormData || body instanceof URLSearchParams) && !('content-type' in x._h)) lines = 'content-type: application/x-www-form-urlencoded;charset=UTF-8\n';
            for (var k in x._h) lines += k + ': ' + x._h[k] + '\n';
            var r = __fetch(x._u, x._m, body === undefined || body === null ? null : String(body), lines, x.withCredentials ? 1 : 0);
            x.readyState = 4;
            x.status = r ? r[0] : 0;
            x._type = r ? r[2] : '';
            x.responseURL = r ? r[3] : '';
            x.responseText = r ? r[1] : '';
            if (x.responseType === 'json') { try { x.response = JSON.parse(x.responseText); } catch (e) { x.response = null; } }
            else x.response = x.responseText;
            // (Ed10 V9: once each: fire calls the on... handlers too)
            ['readystatechange', x.status ? 'load' : 'error', 'loadend'].forEach(function (t) { var e = new Event(t); e.target = x; fire(x, e); });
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
// (Ed10 V9) News that a site pushes as it happens: we can't keep such a connection open yet. As when the
// site itself can't be reached for good: closed, with an error event, so a page falls back on asking.
G.EventSource = function EventSource(url, init) {
    this.url = new URL(String(url), __url()).href;
    this.withCredentials = !!(init && init.withCredentials);
    this.readyState = 0; this.onopen = this.onmessage = this.onerror = null;
    var me = this;
    setTimeout(function () { if (me.readyState !== 2) { me.readyState = 2; dispatch(me, new Event('error')); } }, 1000);     // (not at once: some pages try again straight away, for ever)
};
G.EventSource.prototype = Object.create(EventTarget.prototype);
G.EventSource.prototype.constructor = G.EventSource;
G.EventSource.prototype.close = function () { this.readyState = 2; };
['CONNECTING', 'OPEN', 'CLOSED'].forEach(function (k, i) { G.EventSource[k] = G.EventSource.prototype[k] = i; });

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
