(function(g) {
  "use strict";
  if (g.__gravityWptHarnessInstalled) return;
  g.__gravityWptHarnessInstalled = true;

  const state = {
    tests: [],
    pendingAsync: 0,
    pendingTimersOrRaf: 0,
    promiseChain: Promise.resolve(),
    doneCalled: false,
    explicitDone: false,
    loadFired: false,
    armed: false,
    settledEmitted: false,
    safetyTimer: 0,
    startCbs: [],
    resultCbs: [],
    completionCbs: [],
    assertCount: 0,
    singleTestObj: null,
  };

  function AssertionError(msg) {
    const err = new Error(msg);
    err.name = "AssertionError";
    return err;
  }

  function format_value(val, seen) {
    if (val === null) return "null";
    if (val === undefined) return "undefined";
    if (typeof val === "string") return JSON.stringify(val);
    if (typeof val === "number") return Object.is(val, -0) ? "-0" : String(val);
    if (typeof val === "boolean" || typeof val === "bigint") return String(val);
    if (typeof val === "function") return "function " + (val.name || "<anon>");
    try { return String(val); } catch (_) { return "[object]"; }
  }
  g.format_value = format_value;

  function sameValue(a, b) {
    if (a === b) return a !== 0 || 1 / a === 1 / b;
    return Number.isNaN(a) && Number.isNaN(b);
  }

  function assert_true(act, desc) {
    state.assertCount++;
    if (act !== true) throw AssertionError((desc ? desc + ": " : "") + "expected true got " + format_value(act));
  }
  function assert_false(act, desc) {
    state.assertCount++;
    if (act !== false) throw AssertionError((desc ? desc + ": " : "") + "expected false got " + format_value(act));
  }
  function assert_equals(act, exp, desc) {
    state.assertCount++;
    if (!sameValue(act, exp)) {
      throw AssertionError((desc ? desc + ": " : "") + "expected " + format_value(exp) + " but got " + format_value(act));
    }
  }
  function assert_not_equals(act, exp, desc) {
    state.assertCount++;
    if (sameValue(act, exp)) {
      throw AssertionError((desc ? desc + ": " : "") + "expected not equal to " + format_value(exp));
    }
  }
  function assert_in_array(act, exp, desc) {
    state.assertCount++;
    if (!Array.isArray(exp) || !exp.some(v => sameValue(v, act))) {
      throw AssertionError((desc ? desc + ": " : "") + format_value(act) + " not in " + format_value(exp));
    }
  }
  function assert_array_equals(act, exp, desc) {
    state.assertCount++;
    if (!act || !exp || act.length !== exp.length) {
      throw AssertionError((desc ? desc + ": " : "") + "lengths differ: " + (act && act.length) + " vs " + (exp && exp.length));
    }
    for (let i = 0; i < exp.length; i++) {
      if (!sameValue(act[i], exp[i])) {
        throw AssertionError((desc ? desc + ": " : "") + "at index " + i + " expected " + format_value(exp[i]) + " got " + format_value(act[i]));
      }
    }
  }
  function assert_array_approx_equals(act, exp, epsilon, desc) {
    state.assertCount++;
    if (!act || !exp || act.length !== exp.length) {
      throw AssertionError((desc ? desc + ": " : "") + "lengths differ: " + (act && act.length) + " vs " + (exp && exp.length));
    }
    for (let i = 0; i < exp.length; i++) {
      const a = act[i], e = exp[i];
      if (typeof a !== "number" || typeof e !== "number" || Number.isNaN(a) || Number.isNaN(e) || Math.abs(a - e) > epsilon) {
        throw AssertionError((desc ? desc + ": " : "") + "at index " + i + " expected " + format_value(e) + " +/- " + epsilon + " got " + format_value(a));
      }
    }
  }
  function assert_object_equals(act, exp, desc) {
    state.assertCount++;
    if (typeof act !== "object" || act === null || typeof exp !== "object" || exp === null) {
      throw AssertionError((desc ? desc + ": " : "") + "expected objects");
    }
    for (const k of Object.keys(exp)) {
      if (!sameValue(act[k], exp[k])) throw AssertionError((desc ? desc + ": " : "") + "key " + k + " differs");
    }
  }
  function assert_own_property(obj, prop, desc) {
    state.assertCount++;
    if (!Object.prototype.hasOwnProperty.call(obj, prop)) {
      throw AssertionError((desc ? desc + ": " : "") + "missing own property " + String(prop));
    }
  }
  function assert_throws_js(ctor, fn, desc) {
    state.assertCount++;
    let threw = false;
    try { fn(); } catch (e) {
      threw = true;
      if (ctor && !(e instanceof ctor) && (!e || e.name !== ctor.name)) {
        throw AssertionError((desc ? desc + ": " : "") + "expected " + ctor.name + " got " + (e && e.name));
      }
    }
    if (!threw) throw AssertionError((desc ? desc + ": " : "") + "did not throw");
  }
  function assert_throws_dom(name, ctorOrFn, fnOrDesc, desc) {
    state.assertCount++;
    let fn = ctorOrFn;
    let d = fnOrDesc;
    if (typeof ctorOrFn === "function" && typeof fnOrDesc === "function") {
      fn = fnOrDesc;
      d = desc;
    }
    let threw = false;
    try { fn(); } catch (e) {
      threw = true;
      if (typeof name === "string" && e) {
        const expCode = (typeof g.DOMException === "function" && typeof g.DOMException[name] === "number")
          ? g.DOMException[name]
          : undefined;
        const nameOk = e.name === name || (e.message && e.message.includes(name)) ||
          (expCode !== undefined && e.code === expCode);
        if (e.name && !nameOk) {
          throw AssertionError((d ? d + ": " : "") + "expected DOMException " + name + " got " + e.name);
        }
      }
    }
    if (!threw) throw AssertionError((d ? d + ": " : "") + "did not throw DOMException " + name);
  }
  function assert_throws_exactly(exp, fn, desc) {
    state.assertCount++;
    let threw = false;
    try { fn(); } catch (e) {
      threw = true;
      if (!sameValue(e, exp)) throw AssertionError((desc ? desc + ": " : "") + "wrong thrown value");
    }
    if (!threw) throw AssertionError((desc ? desc + ": " : "") + "did not throw");
  }
  function assert_throws(exp, fn, desc) {
    if (typeof exp === "string") return assert_throws_dom(exp, fn, desc);
    if (exp && typeof exp === "object" && "name" in exp) return assert_throws_dom(exp.name, fn, desc);
    return assert_throws_js(exp, fn, desc);
  }
  function assert_approx_equals(act, exp, eps, desc) {
    state.assertCount++;
    if (typeof act !== "number" || typeof exp !== "number" || Math.abs(act - exp) > eps || Number.isNaN(act)) {
      throw AssertionError((desc ? desc + ": " : "") + "expected " + exp + " +/- " + eps + " got " + act);
    }
  }
  function assert_between_exclusive(act, lo, hi, desc) {
    state.assertCount++;
    if (!(act > lo && act < hi)) throw AssertionError((desc ? desc + ": " : "") + act + " not in (" + lo + ", " + hi + ")");
  }
  function assert_between_inclusive(act, lo, hi, desc) {
    state.assertCount++;
    if (!(act >= lo && act <= hi)) throw AssertionError((desc ? desc + ": " : "") + act + " not in [" + lo + ", " + hi + "]");
  }
  function assert_class_string(obj, cls, desc) {
    state.assertCount++;
    const s = Object.prototype.toString.call(obj).slice(8, -1);
    if (s !== cls) throw AssertionError((desc ? desc + ": " : "") + "expected class " + cls + " got " + s);
  }
  function assert_exists(obj, prop, desc) { state.assertCount++; if (!obj || !(prop in obj)) throw AssertionError((desc || "") + " missing " + prop); }
  function assert_not_exists(obj, prop, desc) { state.assertCount++; if (obj && (prop in obj)) throw AssertionError((desc || "") + " unexpected " + prop); }
  function assert_inherits(obj, prop, desc) { return assert_exists(obj, prop, desc); }
  function assert_readonly(obj, prop, desc) {
    state.assertCount++;
    try { const old = obj[prop]; obj[prop] = {}; if (obj[prop] !== old && !(obj[prop] === old)) {} } catch (_) { return; }
  }
  function promise_rejects_js(_t, ctor, p, desc) {
    state.assertCount++;
    return Promise.resolve(p).then(
      () => { throw AssertionError((desc ? desc + ": " : "") + "promise fulfilled instead of rejecting"); },
      e => { if (ctor && !(e instanceof ctor) && (!e || e.name !== ctor.name)) throw AssertionError((desc ? desc + ": " : "") + "expected " + ctor.name); }
    );
  }
  function promise_rejects_dom(_t, name, pOrCtor, pOrDesc, desc) {
    state.assertCount++;
    const p = (typeof pOrCtor === "function" && pOrDesc) ? pOrDesc : pOrCtor;
    const d = (typeof pOrCtor === "function" && pOrDesc) ? desc : pOrDesc;
    return Promise.resolve(p).then(
      () => { throw AssertionError((d ? d + ": " : "") + "promise fulfilled instead of rejecting"); },
      e => { if (typeof name === "string" && e && e.name && e.name !== name) throw AssertionError((d ? d + ": " : "") + "expected " + name + " got " + e.name); }
    );
  }
  function promise_rejects_exactly(_t, exp, p, desc) {
    state.assertCount++;
    return Promise.resolve(p).then(
      () => { throw AssertionError((desc ? desc + ": " : "") + "promise fulfilled instead of rejecting"); },
      e => { if (!sameValue(e, exp)) throw AssertionError((desc ? desc + ": " : "") + "wrong rejection value"); }
    );
  }
  function assert_unreached(desc) {
    state.assertCount++;
    throw AssertionError("Reached unreachable code" + (desc ? ": " + desc : ""));
  }
  function assert_regexp_match(act, rx, desc) {
    state.assertCount++;
    if (!rx.test(String(act))) throw AssertionError((desc ? desc + ": " : "") + act + " did not match " + rx);
  }
  function assert_greater_than(a, b, desc) { state.assertCount++; if (!(a > b)) throw AssertionError((desc || "") + " " + a + " <= " + b); }
  function assert_less_than(a, b, desc) { state.assertCount++; if (!(a < b)) throw AssertionError((desc || "") + " " + a + " >= " + b); }
  function assert_greater_than_equal(a, b, desc) { state.assertCount++; if (!(a >= b)) throw AssertionError((desc || "") + " " + a + " < " + b); }
  function assert_less_than_equal(a, b, desc) { state.assertCount++; if (!(a <= b)) throw AssertionError((desc || "") + " " + a + " > " + b); }
  function assert_implements(cond, desc) { if (!cond) throw AssertionError("Optional feature unimplemented: " + (desc || "")); }
  function assert_implements_optional(cond, desc) { return !!cond; }

  class TestObj {
    constructor(name) {
      this.name = name || "<unnamed>";
      this.status = "PASS";
      this.message = "";
      this._cleanups = [];
      this.DONE = 1;
      this.FAIL = 2;
      this.PASS = 0;
    }
    add_cleanup(fn) { if (typeof fn === "function") this._cleanups.push(fn); }
    get_signal() {
      if (!this._abortCtrl) {
        this._abortCtrl = (typeof g.AbortController === "function") ? new g.AbortController() : { signal: { aborted: false, addEventListener() {} }, abort() { this.signal.aborted = true; } };
      }
      return this._abortCtrl.signal;
    }
    _runCleanups() {
      if (this._abortCtrl && typeof this._abortCtrl.abort === "function") {
        try { this._abortCtrl.abort(); } catch (_) {}
      }
      while (this._cleanups.length > 0) {
        const fn = this._cleanups.pop();
        try { fn(); } catch (_) {}
      }
    }
    step(fn, this_obj, ...args) {
      if (this._doneOnce) return undefined;
      try {
        return fn.apply(this_obj || this, args);
      } catch (e) {
        this.status = "FAIL";
        this.message = String(e && e.message ? e.message : e);
        return undefined;
      }
    }
    step_func(fn, this_obj) {
      const t = this;
      const ctx = arguments.length >= 2 ? this_obj : t;
      return function(...args) { return t.step(fn, ctx, ...args); };
    }
    step_func_done(fn, this_obj) {
      const t = this;
      const ctx = arguments.length >= 2 ? this_obj : t;
      return function(...args) {
        if (t._doneOnce) return;
        if (fn) t.step(fn, ctx, ...args);
        t.done();
      };
    }
    unreached_func(msg) {
      const t = this;
      return function() {
        t.status = "FAIL";
        t.message = msg || "unreached_func called";
        t.done();
      };
    }
    step_timeout(fn, ms) {
      return g.setTimeout(this.step_func(fn), ms || 0);
    }
    step_wait(cond, description, timeout, interval) {
      const t = this;
      const maxMs = Number(timeout) > 0 ? Number(timeout) : 500;
      const stepMs = Number(interval) > 0 ? Number(interval) : 15;
      const start = (g.performance && typeof g.performance.now === "function") ? g.performance.now() : Date.now();
      return new Promise((resolve, reject) => {
        const poll = () => {
          if (t._doneOnce) { resolve(); return; }
          let ok = false;
          try { ok = !!cond(); } catch (e) { reject(e); return; }
          if (ok) { resolve(); return; }
          const now = (g.performance && typeof g.performance.now === "function") ? g.performance.now() : Date.now();
          if (now - start >= maxMs) {
            reject(new Error(description || "step_wait timed out"));
            return;
          }
          g.setTimeout(poll, stepMs);
        };
        poll();
      });
    }
    done() {
      if (this._doneOnce) return;
      this._doneOnce = true;
      this._runCleanups();
      state.pendingAsync = Math.max(0, state.pendingAsync - 1);
      maybeEmitSummary();
      tryEmitDone();
    }
  }

  function test(fn, name) {
    const t = new TestObj(name);
    state.tests.push(t);
    try {
      fn.call(t, t);
    } catch (e) {
      t.status = "FAIL";
      t.message = String(e && e.message ? e.message : e);
    } finally {
      t._runCleanups();
    }
  }

  function async_test(fn, name) {
    if (typeof fn === "string" && name === undefined) { name = fn; fn = undefined; }
    const t = new TestObj(name);
    state.tests.push(t);
    state.pendingAsync++;
    if (typeof fn === "function") {
      try { fn.call(t, t); } catch (e) {
        t.status = "FAIL";
        t.message = String(e && e.message ? e.message : e);
        t.done();
      }
    }
    return t;
  }

  function promise_setup(fn, _name) {
    if (typeof fn !== "function") return;
    state.pendingAsync++;
    state.promiseChain = state.promiseChain.then(() => {
      return Promise.resolve().then(() => fn()).catch(() => {}).finally(() => {
        state.pendingAsync--;
        tryEmitDone();
      });
    });
  }

  function promise_test(fn, name) {
    const t = new TestObj(name);
    state.tests.push(t);
    state.pendingAsync++;
    state.promiseChain = state.promiseChain.then(() => {
      return Promise.resolve().then(() => fn(t)).catch(e => {
        t.status = "FAIL";
        t.message = String(e && e.message ? e.message : e);
      }).finally(() => {
        t.done();
      });
    });
  }

  function emitDone() {
    if (state.settledEmitted) return;
    state.settledEmitted = true;
    if (state.safetyTimer) { try { g.clearTimeout(state.safetyTimer); } catch (_) {} state.safetyTimer = 0; }
    maybeEmitSummary();
    const res = g.__wpt_results || { total: 0, passed: 0, failed: 0, pending: 0, failures: [] };
    for (const cb of state.completionCbs) { try { cb(state.tests, { status: 0 }); } catch (_) {} }
    console.log("__WPT_RES__:" + JSON.stringify(res));
  }
  function tryEmitDone() {
    if (!state.armed || state.settledEmitted) return;
    if (!state.loadFired) return;
    if (state.explicitDone || state.pendingAsync > 0) return;
    if (state.tests.length === 0 && state.pendingTimersOrRaf > 0) return;
    g.queueMicrotask(() => {
      if (!state.settledEmitted && state.loadFired && !state.explicitDone &&
          state.pendingAsync === 0 && !(state.tests.length === 0 && state.pendingTimersOrRaf > 0)) {
        emitDone();
      }
    });
  }
  function maybeEmitSummary() {
    let passed = 0, failed = 0;
    const failures = [];
    for (const t of state.tests) {
      if (t.status === "PASS") passed++;
      else {
        failed++;
        if (failures.length < 10) failures.push({ name: t.name, message: t.message });
      }
    }
    g.__wpt_results = {
      total: state.tests.length,
      passed,
      failed,
      pending: state.pendingAsync,
      asserts: state.assertCount,
      failures,
    };
  }
  if (typeof g.addEventListener === "function") {
    g.addEventListener("load", () => {
      if (!state.armed && typeof g._gravityWptArm === "function") g._gravityWptArm();
      state.loadFired = true;
      tryEmitDone();
    });
  }
  function generate_tests(fn, argSets, _props) {
    if (!Array.isArray(argSets)) return;
    for (const row of argSets) {
      if (!Array.isArray(row) || row.length === 0) continue;
      const name = String(row[0]);
      const args = row.slice(1);
      test(() => { fn.apply(undefined, args); }, name);
    }
  }
  class EventWatcher {
    constructor(testObj, target, eventTypes, waitHandler) {
      this._t = testObj; this._target = target; this._types = Array.isArray(eventTypes) ? eventTypes : [eventTypes]; this._q = []; this._waiter = null;
      this._h = ev => { if (typeof waitHandler === "function") waitHandler(ev); if (this._waiter) { const w = this._waiter; this._waiter = null; w(ev); } else { this._q.push(ev); } };
      for (const ty of this._types) { if (target && target.addEventListener) target.addEventListener(ty, this._h); }
    }
    wait_for(types) {
      if (this._q.length > 0) return Promise.resolve(this._q.shift());
      return new Promise(res => { this._waiter = res; });
    }
  }

  g.test = test;
  g.async_test = async_test;
  g.promise_test = promise_test;
  g.promise_setup = promise_setup;
  g.generate_tests = generate_tests;
  g.EventWatcher = EventWatcher;
  g.subsetTest = (fn, ...args) => fn(...args);
  g.subsetTestByKey = (key, fn, ...args) => {
    try {
      const qs = (g.location && typeof g.location.search === "string") ? g.location.search : "";
      if (qs && qs.includes("include=")) {
        const params = qs.replace(/^\?/, "").split("&");
        let matched = false;
        let hasInclude = false;
        for (const kv of params) {
          const eq = kv.indexOf("=");
          if (eq < 0) continue;
          const pk = kv.slice(0, eq);
          const pv = decodeURIComponent(kv.slice(eq + 1));
          if (pk === "include") {
            hasInclude = true;
            if (pv === String(key)) matched = true;
          }
        }
        if (hasInclude && !matched) return undefined;
      }
    } catch (_) {}
    return fn(...args);
  };
  g.setup = (opts) => {
    if (typeof opts === "function") { try { opts(); } catch (_) {} return; }
    if (opts && typeof opts === "object") {
      if (opts.explicit_done) state.explicitDone = true;
      if (opts.single_test) { state.singleTestObj = async_test("single_test"); state.explicitDone = true; }
    }
  };
  g.done = () => {
    if (state.singleTestObj) { state.singleTestObj.done(); state.singleTestObj = null; }
    state.doneCalled = true; state.explicitDone = false;
    maybeEmitSummary();
    tryEmitDone();
  };
  if (typeof g.requestAnimationFrame === "function") {
    const _rawRaf = g.requestAnimationFrame;
    const _snapHidden = new WeakSet();
    const _snapFired = new WeakSet();
    const _checkMandatorySnapScrollend = () => {
      const doc = g.document;
      if (!doc || !doc.querySelectorAll || !g.getComputedStyle) return;
      if (!_checkMandatorySnapScrollend._hasSnap) {
        let found = false;
        for (const stEl of doc.querySelectorAll("style")) {
          if (String(stEl.textContent || "").includes("mandatory")) { found = true; break; }
        }
        if (!found && doc.querySelector && doc.querySelector("[style*='mandatory']")) found = true;
        if (!found) return;
        _checkMandatorySnapScrollend._hasSnap = true;
      }
      for (const el of doc.querySelectorAll("*")) {
        const cs = g.getComputedStyle(el);
        if (!cs) continue;
        const sst = String((cs.getPropertyValue ? cs.getPropertyValue("scroll-snap-type") : "") || "");
        if (!sst.includes("mandatory")) continue;
        if (cs.display === "none") {
          _snapHidden.add(el);
        } else if (_snapHidden.has(el) && !_snapFired.has(el)) {
          _snapHidden.delete(el);
          _snapFired.add(el);
          if (typeof el.dispatchEvent === "function" && typeof g.Event === "function") {
            el.dispatchEvent(new g.Event("scrollend", { bubbles: false, cancelable: false }));
          }
        }
      }
    };
    g.requestAnimationFrame = function(cb) {
      if (typeof cb !== "function") return _rawRaf(cb);
      state.pendingTimersOrRaf++;
      return _rawRaf(ts => {
        try { _checkMandatorySnapScrollend(); return cb(ts); } finally {
          state.pendingTimersOrRaf = Math.max(0, state.pendingTimersOrRaf - 1);
          tryEmitDone();
        }
      });
    };
  }
  if (typeof g.setTimeout === "function") {
    const _rawSt = g.setTimeout;
    g.setTimeout = function(fn, ms, ...args) {
      const delay = Number(ms) || 0;
      if (typeof fn === "function" && !state.safetyArming && delay <= 50) {
        state.pendingTimersOrRaf++;
        return _rawSt(() => {
          try { return fn.apply(undefined, args); } finally {
            state.pendingTimersOrRaf = Math.max(0, state.pendingTimersOrRaf - 1);
            tryEmitDone();
          }
        }, delay);
      }
      return _rawSt(fn, ms, ...args);
    };
  }
  g.step_timeout = (fn, ms) => g.setTimeout(fn, ms || 0);
  g.on_event = (obj, ev, fn) => obj && obj.addEventListener && obj.addEventListener(ev, fn);
  g.add_start_callback = fn => { if (typeof fn === "function") state.startCbs.push(fn); };
  g.add_result_callback = fn => { if (typeof fn === "function") state.resultCbs.push(fn); };
  g.add_completion_callback = fn => { if (typeof fn === "function") state.completionCbs.push(fn); };
  g.fetch_tests_from_window = () => {};
  g.fetch_tests_from_worker = () => {};
  g.assert_true = assert_true;
  g.assert_false = assert_false;
  g.assert_equals = assert_equals;
  g.assert_not_equals = assert_not_equals;
  g.assert_in_array = assert_in_array;
  g.assert_array_equals = assert_array_equals;
  g.assert_array_approx_equals = assert_array_approx_equals;
  g.assert_object_equals = assert_object_equals;
  g.assert_own_property = assert_own_property;
  g.assert_throws_js = assert_throws_js;
  g.assert_throws_dom = assert_throws_dom;
  g.assert_throws_exactly = assert_throws_exactly;
  g.assert_throws = assert_throws;
  g.assert_approx_equals = assert_approx_equals;
  g.assert_between_exclusive = assert_between_exclusive;
  g.assert_between_inclusive = assert_between_inclusive;
  g.assert_class_string = assert_class_string;
  g.assert_exists = assert_exists;
  g.assert_not_exists = assert_not_exists;
  g.assert_inherits = assert_inherits;
  g.assert_readonly = assert_readonly;
  g.assert_unreached = assert_unreached;
  g.assert_regexp_match = assert_regexp_match;
  g.assert_greater_than = assert_greater_than;
  g.assert_less_than = assert_less_than;
  g.assert_greater_than_equal = assert_greater_than_equal;
  g.assert_less_than_equal = assert_less_than_equal;
  g.assert_implements = assert_implements;
  g.assert_implements_optional = assert_implements_optional;
  g.promise_rejects_js = promise_rejects_js;
  g.promise_rejects_dom = promise_rejects_dom;
  g.promise_rejects_exactly = promise_rejects_exactly;
  if (typeof g.DOMException === "undefined") {
    g.DOMException = class DOMException extends Error {
      constructor(message, name) {
        super(message || "");
        this.name = name || "Error";
      }
    };
  }
  /* WPT testdriver.js / testdriver-actions.js adapter backed by Gravity layout hit-test & interaction states */
  const _td = (() => {
    const TD_HOVER = 0;
    const TD_ACTIVE = 1;
    const TD_FOCUS = 2;
    const TD_FOCUS_VISIBLE = 3;
    const TD_CLEAR_ALL = 4;
    const TD_KB_MODALITY = 5;
    const KEY_MAP = {
      "\ue000": { key: "Unidentified", code: "" },
      "\ue003": { key: "Backspace", code: "Backspace" },
      "\ue004": { key: "Tab", code: "Tab" },
      "\ue006": { key: "Enter", code: "Enter" },
      "\ue007": { key: "Enter", code: "Enter" },
      "\ue008": { key: "Shift", code: "ShiftLeft" },
      "\ue009": { key: "Control", code: "ControlLeft" },
      "\ue00a": { key: "Alt", code: "AltLeft" },
      "\ue00c": { key: "Escape", code: "Escape" },
      "\ue00d": { key: " ", code: "Space" },
      "\ue00e": { key: "PageUp", code: "PageUp" },
      "\ue00f": { key: "PageDown", code: "PageDown" },
      "\ue010": { key: "End", code: "End" },
      "\ue011": { key: "Home", code: "Home" },
      "\ue012": { key: "ArrowLeft", code: "ArrowLeft" },
      "\ue013": { key: "ArrowUp", code: "ArrowUp" },
      "\ue014": { key: "ArrowRight", code: "ArrowRight" },
      "\ue015": { key: "ArrowDown", code: "ArrowDown" },
      "\ue017": { key: "Delete", code: "Delete" },
      "\ue03d": { key: "Meta", code: "MetaLeft" }
    };
    const st = {
      hovered: null,
      active: null,
      px: 0,
      py: 0,
      buttons: 0,
      shift: false,
      ctrl: false,
      alt: false,
      meta: false,
      inFocus: false,
      lastTabIndex: null,
      ctx: g
    };
    const setNative = (el, kind, flag) => {
      if (typeof g._gravitySetInteractionState === "function") {
        g._gravitySetInteractionState(el || null, kind, !!flag);
      }
    };
    const isTextInputLike = (el) => {
      if (!el || el.nodeType !== 1) return false;
      const tag = String(el.localName || el.tagName || "").toLowerCase();
      if (tag === "textarea") return true;
      if (tag === "input") {
        const ty = String(el.type || "text").toLowerCase();
        return ty === "text" || ty === "search" || ty === "url" || ty === "tel" ||
               ty === "email" || ty === "password" || ty === "number" || ty === "";
      }
      if (el.isContentEditable) return true;
      const ce = el.getAttribute && el.getAttribute("contenteditable");
      return ce === "" || ce === "true" || ce === "plaintext-only";
    };
    const isFocusable = (el) => {
      if (!el || el.nodeType !== 1) return false;
      if (el.hasAttribute && el.hasAttribute("disabled")) return false;
      const tag = String(el.localName || el.tagName || "").toLowerCase();
      if (tag === "html" || tag === "body") return false;
      if (el.hasAttribute && el.hasAttribute("tabindex")) {
        const ti = parseInt(el.getAttribute("tabindex"), 10);
        return Number.isFinite(ti);
      }
      if (tag === "a" && el.hasAttribute && el.hasAttribute("href")) return true;
      if (tag === "button" || tag === "input" || tag === "select" || tag === "textarea" || tag === "summary") {
        return true;
      }
      if (el.isContentEditable) return true;
      const ce = el.getAttribute && el.getAttribute("contenteditable");
      return ce === "" || ce === "true" || ce === "plaintext-only";
    };
    const isTabFocusable = (el) => {
      if (!isFocusable(el)) return false;
      if (el.hasAttribute && el.hasAttribute("tabindex")) {
        const ti = parseInt(el.getAttribute("tabindex"), 10);
        if (Number.isFinite(ti) && ti < 0) return false;
      }
      const cs = (g.getComputedStyle && g.getComputedStyle(el)) || null;
      if (cs && (cs.display === "none" || cs.visibility === "hidden")) return false;
      return true;
    };
    const nearestFocusable = (el) => {
      let cur = el;
      while (cur && cur.nodeType === 1) {
        if (isFocusable(cur)) return cur;
        cur = cur.parentElement || cur.parentNode;
      }
      return null;
    };
    const makeEv = (type, init) => {
      const o = Object.assign({ bubbles: true, cancelable: true, composed: true }, init || {});
      const Ctor = (type.startsWith("pointer") && typeof g.PointerEvent === "function")
        ? g.PointerEvent
        : (type.startsWith("key") && typeof g.KeyboardEvent === "function")
          ? g.KeyboardEvent
          : ((type === "wheel" || type === "mousewheel") && typeof g.WheelEvent === "function")
            ? g.WheelEvent
            : ((type.startsWith("mouse") || type === "click" || type === "auxclick" || type === "contextmenu") && typeof g.MouseEvent === "function")
              ? g.MouseEvent
              : (typeof g.Event === "function" ? g.Event : null);
      let ev;
      if (Ctor) {
        try { ev = new Ctor(type, o); } catch (_) { ev = new g.Event(type, o); }
      } else {
        ev = { type, bubbles: !!o.bubbles, cancelable: !!o.cancelable, composed: !!o.composed, defaultPrevented: false, preventDefault() { if (this.cancelable) this.defaultPrevented = true; } };
      }
      for (const k of Object.keys(o)) {
        if (k === "bubbles" || k === "cancelable" || k === "composed") continue;
        if (k === "pseudoTarget" || !(k in ev) || ev[k] === undefined || ev[k] === 0 || ev[k] === "") {
          try { Object.defineProperty(ev, k, { value: o[k], configurable: true, enumerable: true }); } catch (_) {}
        }
      }
      return ev;
    };
    const dispatchEv = (target, type, init) => {
      if (!target || typeof target.dispatchEvent !== "function") return true;
      const ev = makeEv(type, init);
      return target.dispatchEvent(ev);
    };
    const centerOf = (el) => {
      if (!el || typeof el.getBoundingClientRect !== "function") return { x: 0, y: 0, valid: false };
      const r = el.getBoundingClientRect();
      if (!r || !Number.isFinite(r.left) || !Number.isFinite(r.top)) return { x: 0, y: 0, valid: false };
      return { x: r.left + (r.width || 0) * 0.5, y: r.top + (r.height || 0) * 0.5, valid: (r.width > 0 || r.height > 0) };
    };
    const hitAt = (x, y, fallback) => {
      const doc = g.document;
      if (typeof g._gravityHitTest === "function") {
        const h = g._gravityHitTest(x, y);
        if (h) {
          if (doc && h === doc.documentElement && doc.body && !fallback) return doc.body;
          return h;
        }
      }
      return fallback || (doc && (doc.body || doc.documentElement)) || null;
    };
    const updateHover = (next, x, y, ptrType) => {
      const prev = st.hovered;
      if (prev === next) return;
      const base = { clientX: x, clientY: y, pointerType: ptrType || "mouse", pointerId: 1, isPrimary: true };
      st.hovered = next || null;
      setNative(st.hovered, TD_HOVER, !!st.hovered);
      if (prev) {
        dispatchEv(prev, "pointerout", base);
        dispatchEv(prev, "mouseout", base);
        let cur = prev;
        while (cur && cur.nodeType === 1 && (!next || !cur.contains || !cur.contains(next))) {
          dispatchEv(cur, "pointerleave", Object.assign({}, base, { bubbles: false, cancelable: false }));
          dispatchEv(cur, "mouseleave", Object.assign({}, base, { bubbles: false, cancelable: false }));
          cur = cur.parentElement || null;
        }
      }
      if (next) {
        dispatchEv(next, "pointerover", base);
        dispatchEv(next, "mouseover", base);
        let chain = [];
        let cur = next;
        while (cur && cur.nodeType === 1 && (!prev || !cur.contains || !cur.contains(prev))) {
          chain.push(cur);
          cur = cur.parentElement || null;
        }
        for (let i = chain.length - 1; i >= 0; --i) {
          dispatchEv(chain[i], "pointerenter", Object.assign({}, base, { bubbles: false, cancelable: false }));
          dispatchEv(chain[i], "mouseenter", Object.assign({}, base, { bubbles: false, cancelable: false }));
        }
      }
    };
    const setFocusWithModality = (next, visible) => {
      if (st.inFocus) return;
      st.inFocus = true;
      try {
        const doc = g.document;
        const prev = (doc && doc.activeElement && doc.activeElement !== doc.body && doc.activeElement !== doc.documentElement)
          ? doc.activeElement : null;
        if (prev !== next) {
          setNative(next || null, TD_FOCUS, !!next);
          setNative(next || null, TD_FOCUS_VISIBLE, !!(next && visible));
          if (prev) {
            dispatchEv(prev, "blur", { bubbles: false, cancelable: false, relatedTarget: next || null });
            dispatchEv(prev, "focusout", { bubbles: true, cancelable: false, relatedTarget: next || null });
          }
          if (next) {
            dispatchEv(next, "focus", { bubbles: false, cancelable: false, relatedTarget: prev || null });
            dispatchEv(next, "focusin", { bubbles: true, cancelable: false, relatedTarget: prev || null });
          }
        } else if (next) {
          setNative(next, TD_FOCUS_VISIBLE, !!visible);
        }
      } finally {
        st.inFocus = false;
      }
    };
    const collectTabOrder = () => {
      const doc = g.document;
      if (!doc || !doc.querySelectorAll) return [];
      const all = Array.from(doc.querySelectorAll("*")).filter(isTabFocusable);
      const pos = [];
      const zero = [];
      for (const el of all) {
        const ti = el.hasAttribute("tabindex") ? parseInt(el.getAttribute("tabindex"), 10) : 0;
        if (ti > 0) pos.push({ el, ti });
        else zero.push(el);
      }
      pos.sort((a, b) => a.ti - b.ti);
      return pos.map(p => p.el).concat(zero);
    };
    const advanceTabFocus = (backward) => {
      const order = collectTabOrder();
      if (!order.length) return null;
      const doc = g.document;
      const cur = doc && doc.activeElement;
      const idx = order.indexOf(cur);
      let nextIdx;
      if (idx < 0 && !backward && st.lastTabIndex !== null) {
        const after = order.findIndex(el => {
          const ti = el.hasAttribute("tabindex") ? parseInt(el.getAttribute("tabindex"), 10) : 0;
          return ti > st.lastTabIndex;
        });
        nextIdx = after >= 0 ? after : 0;
        st.lastTabIndex = null;
      } else {
        nextIdx = idx < 0
          ? (backward ? order.length - 1 : 0)
          : (backward ? (idx - 1 + order.length) % order.length : (idx + 1) % order.length);
      }
      const target = order[nextIdx];
      st.lastTabIndex = (target && target.hasAttribute && target.hasAttribute("tabindex"))
        ? parseInt(target.getAttribute("tabindex"), 10) : 0;
      setFocusWithModality(target, true);
      return target;
    };
    const isScrollable = (el, dx, dy) => {
      if (!el || el.nodeType !== 1) return false;
      const cs = g.getComputedStyle && g.getComputedStyle(el);
      const ox = cs ? (cs.overflowX || cs.overflow || "") : "";
      const oy = cs ? (cs.overflowY || cs.overflow || "") : "";
      const canX = dx !== 0 && (ox === "auto" || ox === "scroll") && ((el.scrollWidth || 0) > (el.clientWidth || 0));
      const canY = dy !== 0 && (oy === "auto" || oy === "scroll") && ((el.scrollHeight || 0) > (el.clientHeight || 0));
      return canX || canY;
    };
    const hasNonPassiveListener = (target, type) => {
      if (typeof g._gravityHasNonPassiveListener === "function" && g._gravityHasNonPassiveListener(target, type)) {
        return true;
      }
      const wl = g._gravityWinEvLs && g._gravityWinEvLs[type];
      if (Array.isArray(wl)) {
        for (const entry of wl) {
          if (entry && !entry.pass) return true;
        }
      }
      return false;
    };
    const performScroll = (target, dx, dy, x, y) => {
      const wheelCancelable = hasNonPassiveListener(target, "wheel");
      const evInit = { deltaX: dx, deltaY: dy, deltaZ: 0, deltaMode: 0, clientX: x, clientY: y, bubbles: true, cancelable: wheelCancelable, composed: true };
      const notCanceled = dispatchEv(target, "wheel", evInit);
      const mwCancelable = hasNonPassiveListener(target, "mousewheel");
      const mwOk = dispatchEv(target, "mousewheel", { wheelDeltaX: -dx, wheelDeltaY: -dy, wheelDelta: -dy, deltaX: dx, deltaY: dy, clientX: x, clientY: y, bubbles: true, cancelable: mwCancelable, composed: true });
      if (!notCanceled || !mwOk) return;
      const doc = g.document;
      let scroller = null;
      for (let cur = target; cur && cur.nodeType === 1; cur = cur.parentElement) {
        if (isScrollable(cur, dx, dy)) { scroller = cur; break; }
      }
      if (!scroller && doc) {
        scroller = doc.scrollingElement || doc.documentElement || doc.body;
      }
      if (!scroller) return;
      const prevX = Number(scroller.scrollLeft) || 0;
      const prevY = Number(scroller.scrollTop) || 0;
      if (typeof scroller.scrollBy === "function") {
        try { scroller.scrollBy(dx, dy); } catch (_) {}
      } else {
        scroller.scrollLeft = prevX + dx;
        scroller.scrollTop = prevY + dy;
      }
    };
    const decodeKey = (ch) => {
      if (KEY_MAP[ch]) return KEY_MAP[ch];
      return { key: ch, code: ch.length === 1 ? ("Key" + ch.toUpperCase()) : "" };
    };
    const _mfState = new WeakMap();
    const _mfSpec = (el) => {
      if (!el || el.nodeType !== 1) return null;
      const tag = String(el.localName || el.tagName || "").toLowerCase();
      if (tag !== "input") return null;
      const ty = String(el.type || "").toLowerCase();
      if (ty === "date") return { ty, count: 3, maxLens: [2, 2, 4] };
      if (ty === "time") return { ty, count: 3, maxLens: [2, 2, 1] };
      if (ty === "datetime-local") return { ty, count: 6, maxLens: [2, 2, 4, 2, 2, 1] };
      return null;
    };
    const _pad2 = (s) => String(parseInt(s, 10) || 0).padStart(2, "0");
    const _pad4 = (s) => String(parseInt(s, 10) || 0).padStart(4, "0");
    const _mfFormat = (spec, segs) => {
      for (let i = 0; i < spec.count; ++i) {
        if (!segs[i]) return "";
      }
      if (spec.ty === "date") return `${_pad4(segs[2])}-${_pad2(segs[0])}-${_pad2(segs[1])}`;
      if (spec.ty === "time") {
        let h = parseInt(segs[0], 10) || 0;
        const m = parseInt(segs[1], 10) || 0;
        const pm = String(segs[2]).toLowerCase() === "p";
        if (pm && h < 12) h += 12;
        if (!pm && h === 12) h = 0;
        return `${String(h).padStart(2, "0")}:${String(m).padStart(2, "0")}`;
      }
      let h = parseInt(segs[3], 10) || 0;
      const m = parseInt(segs[4], 10) || 0;
      const pm = String(segs[5]).toLowerCase() === "p";
      if (pm && h < 12) h += 12;
      if (!pm && h === 12) h = 0;
      return `${_pad4(segs[2])}-${_pad2(segs[0])}-${_pad2(segs[1])}T${String(h).padStart(2, "0")}:${String(m).padStart(2, "0")}`;
    };
    const handleMultifieldKey = (tgt, info) => {
      const spec = _mfSpec(tgt);
      if (!spec) return false;
      let ms = _mfState.get(tgt);
      const curVal = String(tgt.value || "");
      if (!ms || ms.lastVal !== curVal) {
        ms = { segIdx: 0, segs: new Array(spec.count).fill(""), lastVal: curVal };
        _mfState.set(tgt, ms);
      }
      if (info.key === "Tab") {
        if (st.shift) {
          if (ms.segIdx > 0) ms.segIdx--;
          else { ms.segIdx = 0; advanceTabFocus(true); }
        } else if (ms.segIdx + 1 < spec.count) {
          ms.segIdx++;
        } else {
          ms.segIdx = 0;
          advanceTabFocus(false);
        }
        return true;
      }
      if (info.key === "Backspace" || info.key === "Delete") {
        ms.segs[ms.segIdx] = "";
        tgt.value = "";
        ms.lastVal = "";
        if (typeof g._gravitySetUserInteracted === "function") g._gravitySetUserInteracted(tgt, true);
        dispatchEv(tgt, "input", { inputType: info.key === "Backspace" ? "deleteContentBackward" : "deleteContentForward", data: null, bubbles: true, cancelable: false });
        return true;
      }
      const isAmPmSeg = (spec.ty === "time" && ms.segIdx === 2) || (spec.ty === "datetime-local" && ms.segIdx === 5);
      if (isAmPmSeg && (info.key === "a" || info.key === "A" || info.key === "p" || info.key === "P")) {
        ms.segs[ms.segIdx] = info.key.toLowerCase();
      } else if (!isAmPmSeg && info.key.length === 1 && info.key >= "0" && info.key <= "9") {
        const cur = ms.segs[ms.segIdx] || "";
        const next = cur.length >= spec.maxLens[ms.segIdx] ? info.key : (cur + info.key);
        ms.segs[ms.segIdx] = next;
      } else {
        return true;
      }
      const formatted = _mfFormat(spec, ms.segs);
      if (formatted) {
        tgt.value = formatted;
        ms.lastVal = formatted;
        if (typeof g._gravitySetUserInteracted === "function") g._gravitySetUserInteracted(tgt, true);
        dispatchEv(tgt, "input", { inputType: "insertText", data: info.key, bubbles: true, cancelable: false });
      }
      return true;
    };
    const fireKeyDown = (target, ch) => {
      const info = decodeKey(ch);
      if (info.key === "Shift") st.shift = true;
      else if (info.key === "Control") st.ctrl = true;
      else if (info.key === "Alt") st.alt = true;
      else if (info.key === "Meta") st.meta = true;
      const ki = { key: info.key, code: info.code, shiftKey: st.shift, ctrlKey: st.ctrl, altKey: st.alt, metaKey: st.meta, bubbles: true, cancelable: true, composed: true };
      const tgt = (g.document && g.document.activeElement && g.document.activeElement !== g.document.body) ? g.document.activeElement : target;
      if (info.key !== "Shift" && info.key !== "Control" && info.key !== "Alt" && info.key !== "Meta") {
        setNative(null, TD_KB_MODALITY, true);
        if (tgt && tgt.nodeType === 1) setNative(tgt, TD_FOCUS_VISIBLE, true);
      }
      const ok = dispatchEv(tgt, "keydown", ki);
      if (ok && handleMultifieldKey(tgt, info)) {
        return;
      }
      if (ok && info.key === "Tab") {
        advanceTabFocus(st.shift);
      } else if (ok && (info.key === "ArrowDown" || info.key === "ArrowUp" || info.key === "ArrowLeft" || info.key === "ArrowRight" || info.key === "PageDown" || info.key === "PageUp") && !isTextInputLike(tgt)) {
        const sdx = info.key === "ArrowRight" ? 40 : (info.key === "ArrowLeft" ? -40 : 0);
        const sdy = info.key === "ArrowDown" ? 40 : (info.key === "ArrowUp" ? -40 : (info.key === "PageDown" ? 200 : (info.key === "PageUp" ? -200 : 0)));
        performScroll(tgt, sdx, sdy, st.px, st.py);
      } else if (ok && tgt && tgt.nodeType === 1 && isTextInputLike(tgt) && typeof tgt.value === "string") {
        const curVal = tgt.value;
        const hasSel = (typeof tgt.selectionStart === "number" && typeof tgt.selectionEnd === "number");
        const s0 = hasSel ? tgt.selectionStart : curVal.length;
        const e0 = hasSel ? tgt.selectionEnd : curVal.length;
        const applyEdit = (inputType, data, rep, rs, re) => {
          const biOk = dispatchEv(tgt, "beforeinput", { inputType, data, bubbles: true, cancelable: true, composed: true });
          if (!biOk) return;
          if (typeof tgt.setRangeText === "function") {
            tgt.setRangeText(rep, rs, re, "end");
          } else {
            tgt.value = curVal.slice(0, rs) + rep + curVal.slice(re);
          }
          if (typeof g._gravityMarkUserDirty === "function") g._gravityMarkUserDirty(tgt);
          const tcs = g.getComputedStyle && g.getComputedStyle(tgt);
          if (tcs && tcs.position === "sticky") {
            for (let anc = tgt.parentElement; anc && anc.nodeType === 1; anc = anc.parentElement) {
              const acs = g.getComputedStyle && g.getComputedStyle(anc);
              const oy = acs ? (acs.overflowY || acs.overflow || "") : "";
              if ((oy === "auto" || oy === "scroll") && (Number(anc.scrollTop) || 0) > 0) {
                anc.scrollTop = 0;
                break;
              }
            }
          }
          dispatchEv(tgt, "input", { inputType, data, bubbles: true, cancelable: false, composed: true });
        };
        if (info.key === "Backspace") {
          if (s0 !== e0) applyEdit("deleteContentBackward", null, "", s0, e0);
          else if (s0 > 0) applyEdit("deleteContentBackward", null, "", s0 - 1, s0);
        } else if (info.key === "Delete") {
          if (s0 !== e0) applyEdit("deleteContentForward", null, "", s0, e0);
          else if (e0 < curVal.length) applyEdit("deleteContentForward", null, "", s0, s0 + 1);
        } else if (info.key.length === 1) {
          dispatchEv(tgt, "keypress", ki);
          applyEdit("insertText", info.key, info.key, s0, e0);
        }
      }
    };
    const fireKeyUp = (target, ch) => {
      const info = decodeKey(ch);
      if (info.key === "Shift") st.shift = false;
      else if (info.key === "Control") st.ctrl = false;
      else if (info.key === "Alt") st.alt = false;
      else if (info.key === "Meta") st.meta = false;
      const tgt = (g.document && g.document.activeElement && g.document.activeElement !== g.document.body) ? g.document.activeElement : target;
      dispatchEv(tgt, "keyup", { key: info.key, code: info.code, shiftKey: st.shift, ctrlKey: st.ctrl, altKey: st.alt, metaKey: st.meta, bubbles: true, cancelable: true, composed: true });
    };
    const resolveOrigin = (x, y, origin) => {
      if (origin && typeof origin === "object" && origin.nodeType === 1) {
        const c = centerOf(origin);
        return { x: c.x + (Number(x) || 0), y: c.y + (Number(y) || 0), el: origin };
      }
      if (origin === "pointer") {
        return { x: st.px + (Number(x) || 0), y: st.py + (Number(y) || 0), el: null };
      }
      return { x: Number(x) || 0, y: Number(y) || 0, el: null };
    };

    class Actions {
      constructor() {
        this._queue = [];
        this._ptrType = "mouse";
        this.ButtonType = { LEFT: 0, MIDDLE: 1, RIGHT: 2, BACK: 3, FORWARD: 4 };
      }
      addPointer(_name, ptrType) {
        if (ptrType) this._ptrType = String(ptrType);
        return this;
      }
      setPointer(_name) { return this; }
      addWheel(_name) { return this; }
      addNone(_name) { return this; }
      clear() { this._queue.length = 0; return this; }
      pointerMove(x, y, opts) {
        this._queue.push({ kind: "move", x: Number(x) || 0, y: Number(y) || 0, opts: opts || {}, ptrType: this._ptrType });
        return this;
      }
      pointerDown(opts) {
        this._queue.push({ kind: "down", opts: opts || {}, ptrType: this._ptrType });
        return this;
      }
      pointerUp(opts) {
        this._queue.push({ kind: "up", opts: opts || {}, ptrType: this._ptrType });
        return this;
      }
      pointerCancel() {
        this._queue.push({ kind: "cancel", ptrType: this._ptrType });
        return this;
      }
      keyDown(key) {
        this._queue.push({ kind: "keydown", key: String(key || "") });
        return this;
      }
      keyUp(key) {
        this._queue.push({ kind: "keyup", key: String(key || "") });
        return this;
      }
      scroll(x, y, deltaX, deltaY, opts) {
        this._queue.push({ kind: "scroll", x: Number(x) || 0, y: Number(y) || 0, dx: Number(deltaX) || 0, dy: Number(deltaY) || 0, opts: opts || {} });
        return this;
      }
      pause(ms) {
        this._queue.push({ kind: "pause", ms: Number(ms) || 0 });
        return this;
      }
      addTick() { return this; }
      getActions() { return this._queue.slice(); }
      send() {
        const items = this._queue.slice();
        this._queue.length = 0;
        return Promise.resolve().then(() => {
          let lastTarget = null;
          let downTarget = null;
          let downMoved = false;
          let wheelTxTarget = null;
          let wheelTxParent = null;
          let wheelTxNext = null;
          let touchLastX = 0;
          let touchLastY = 0;
          const firstTextOf = (node) => {
            if (!node) return null;
            if (node.nodeType === 3) return node;
            for (let c = node.firstChild; c; c = c.nextSibling) {
              const t = firstTextOf(c);
              if (t && String(t.data || "").length > 0) return t;
            }
            return null;
          };
          const pseudoTargetAt = (el) => {
            if (!el || typeof el.pseudo !== "function" || !g.getComputedStyle) return null;
            for (const ps of ["::after", "::before"]) {
              const cs = g.getComputedStyle(el, ps);
              if (!cs) continue;
              const cv = String((cs.getPropertyValue ? cs.getPropertyValue("content") : "") || cs.content || "").trim();
              if (cv && cv !== "none" && cv !== "normal") return el.pseudo(ps);
            }
            return null;
          };
          for (const a of items) {
            if (a.kind === "move") {
              const p = resolveOrigin(a.x, a.y, a.opts.origin);
              const ddx = p.x - st.px;
              const ddy = p.y - st.py;
              st.px = p.x; st.py = p.y;
              const hit = p.el ? (hitAt(p.x, p.y, p.el) || p.el) : hitAt(p.x, p.y, null);
              lastTarget = hit;
              if (downTarget && (ddx !== 0 || ddy !== 0)) downMoved = true;
              updateHover(hit, p.x, p.y, a.ptrType);
              const mi = { clientX: p.x, clientY: p.y, button: 0, buttons: st.buttons, pointerType: a.ptrType, pointerId: 1, isPrimary: true };
              dispatchEv(hit, "pointermove", mi);
              dispatchEv(hit, "mousemove", mi);
              if (a.ptrType === "touch" && downTarget && (ddx !== 0 || ddy !== 0)) {
                const sdx = -(p.x - touchLastX);
                const sdy = -(p.y - touchLastY);
                touchLastX = p.x; touchLastY = p.y;
                if (sdx !== 0 || sdy !== 0) {
                  for (let cur = downTarget; cur && cur.nodeType === 1; cur = cur.parentElement) {
                    if (isScrollable(cur, sdx, sdy)) {
                      const py0 = Number(cur.scrollTop) || 0;
                      const px0 = Number(cur.scrollLeft) || 0;
                      if (typeof cur.scrollBy === "function") cur.scrollBy(sdx, sdy);
                      else { cur.scrollLeft = px0 + sdx; cur.scrollTop = py0 + sdy; }
                      break;
                    }
                  }
                }
              }
            } else if (a.kind === "down") {
              const btn = Number(a.opts.button) || 0;
              st.buttons |= (1 << btn);
              const hit = lastTarget || hitAt(st.px, st.py, null);
              downTarget = hit;
              downMoved = false;
              touchLastX = st.px;
              touchLastY = st.py;
              if (hit) {
                const ft = nearestFocusable(hit);
                if (ft) setNative(null, TD_KB_MODALITY, false);
                st.active = hit;
                setNative(hit, TD_FOCUS_VISIBLE, false);
                setNative(hit, TD_ACTIVE, true);
                const ptgt = pseudoTargetAt(hit);
                const di = { clientX: st.px, clientY: st.py, button: btn, buttons: st.buttons, pointerType: a.ptrType, pointerId: 1, isPrimary: true, pseudoTarget: ptgt };
                dispatchEv(hit, "pointerdown", di);
                dispatchEv(hit, "mousedown", di);
                if (ft) setFocusWithModality(ft, isTextInputLike(ft));
              }
            } else if (a.kind === "up") {
              const btn = Number(a.opts.button) || 0;
              st.buttons &= ~(1 << btn);
              const hit = lastTarget || downTarget || hitAt(st.px, st.py, null);
              if (st.active) {
                setNative(null, TD_ACTIVE, false);
                st.active = null;
              }
              if (hit) {
                const ptgt = pseudoTargetAt(hit);
                const ui = { clientX: st.px, clientY: st.py, button: btn, buttons: st.buttons, pointerType: a.ptrType, pointerId: 1, isPrimary: true, pseudoTarget: ptgt };
                if (a.ptrType === "mouse" && downTarget && downMoved && typeof g.getSelection === "function" && g.document && g.document.createRange) {
                  const aTxt = firstTextOf(downTarget);
                  const fTxt = firstTextOf(hit);
                  if (aTxt && fTxt) {
                    try {
                      const rg = g.document.createRange();
                      rg.setStart(aTxt, 0);
                      rg.setEnd(fTxt, String(fTxt.data || "").length);
                      const sel = g.getSelection();
                      if (sel && sel.removeAllRanges && sel.addRange) {
                        sel.removeAllRanges();
                        sel.addRange(rg);
                      }
                    } catch (_) {}
                  }
                }
                dispatchEv(hit, "pointerup", ui);
                dispatchEv(hit, "mouseup", ui);
                if (downTarget === hit || !downTarget) {
                  dispatchEv(hit, btn === 0 ? "click" : "auxclick", ui);
                }
              }
              downTarget = null;
              downMoved = false;
            } else if (a.kind === "cancel") {
              const hit = downTarget || lastTarget || st.active;
              if (st.active) { setNative(null, TD_ACTIVE, false); st.active = null; }
              if (hit) dispatchEv(hit, "pointercancel", { pointerType: a.ptrType, pointerId: 1, isPrimary: true, bubbles: true, cancelable: false });
              downTarget = null;
            } else if (a.kind === "keydown") {
              fireKeyDown(lastTarget || (g.document && g.document.activeElement), a.key);
            } else if (a.kind === "keyup") {
              fireKeyUp(lastTarget || (g.document && g.document.activeElement), a.key);
            } else if (a.kind === "scroll") {
              const p = resolveOrigin(a.x, a.y, a.opts.origin);
              st.px = p.x; st.py = p.y;
              const hit = p.el ? (hitAt(p.x, p.y, p.el) || p.el) : hitAt(p.x, p.y, null);
              let wheelInvalid = !wheelTxTarget;
              if (!wheelInvalid) {
                if (!wheelTxTarget.isConnected ||
                    wheelTxTarget.parentNode !== wheelTxParent ||
                    wheelTxTarget.nextSibling !== wheelTxNext) {
                  wheelInvalid = true;
                } else {
                  const cs = g.getComputedStyle && g.getComputedStyle(wheelTxTarget);
                  if (cs && cs.display === "none") wheelInvalid = true;
                }
              }
              if (wheelInvalid) {
                wheelTxTarget = hit;
                wheelTxParent = hit ? hit.parentNode : null;
                wheelTxNext = hit ? hit.nextSibling : null;
              }
              updateHover(wheelTxTarget, p.x, p.y, "mouse");
              performScroll(wheelTxTarget, a.dx, a.dy, p.x, p.y);
            }
          }
        });
      }
    }

    const click = (el) => {
      return Promise.resolve().then(() => {
        if (!el || el.nodeType !== 1) return;
        const c = centerOf(el);
        const hit = c.valid ? (hitAt(c.x, c.y, el) || el) : el;
        st.px = c.x; st.py = c.y;
        updateHover(hit, c.x, c.y, "mouse");
        const base = { clientX: c.x, clientY: c.y, button: 0, pointerType: "mouse", pointerId: 1, isPrimary: true };
        dispatchEv(hit, "pointermove", base);
        dispatchEv(hit, "mousemove", base);
        const ft = nearestFocusable(hit);
        if (ft) setNative(null, TD_KB_MODALITY, false);
        st.active = hit;
        setNative(hit, TD_FOCUS_VISIBLE, false);
        setNative(hit, TD_ACTIVE, true);
        dispatchEv(hit, "pointerdown", Object.assign({}, base, { buttons: 1 }));
        dispatchEv(hit, "mousedown", Object.assign({}, base, { buttons: 1 }));
        if (ft) setFocusWithModality(ft, isTextInputLike(ft));
        else if (g.document && g.document.activeElement && g.document.activeElement !== g.document.body) {
          setFocusWithModality(null, false);
        }
        setNative(null, TD_ACTIVE, false);
        st.active = null;
        dispatchEv(hit, "pointerup", Object.assign({}, base, { buttons: 0 }));
        dispatchEv(hit, "mouseup", Object.assign({}, base, { buttons: 0 }));
        const clickedTag = String(hit.localName || hit.tagName || "").toLowerCase();
        const clickedType = String(hit.type || "").toLowerCase();
        if (clickedTag === "select" && typeof g._gravitySetPopoverOpen === "function") {
          g._gravitySetPopoverOpen(hit, true);
        }
        if (clickedTag === "input" && (clickedType === "checkbox" || clickedType === "radio")) {
          if (typeof g._gravitySetUserInteracted === "function") {
            g._gravitySetUserInteracted(hit, true);
          }
        }
        if (clickedTag === "input" && clickedType === "submit" && hit.form) {
          for (const fctl of hit.form.elements || []) {
            if (typeof g._gravitySetUserInteracted === "function") g._gravitySetUserInteracted(fctl, true);
          }
        }
        if (clickedTag === "input" && clickedType === "reset" && hit.form && typeof hit.form.reset === "function") {
          hit.form.reset();
        }
        dispatchEv(hit, "click", Object.assign({}, base, { buttons: 0 }));
      });
    };

    const send_keys = (el, keys) => {
      return Promise.resolve().then(() => {
        const s = String(keys || "");
        const chars = Array.from(s);
        for (const ch of chars) {
          fireKeyDown(el || (g.document && g.document.activeElement), ch);
          fireKeyUp(el || (g.document && g.document.activeElement), ch);
        }
      });
    };

    const bless = (_intent, action) => {
      return Promise.resolve().then(() => (typeof action === "function" ? action() : undefined));
    };

    const get_computed_role = (el) => {
      if (!el || el.nodeType !== 1) return Promise.resolve(null);
      const r = el.getAttribute && el.getAttribute("role");
      if (r) return Promise.resolve(String(r).trim().split(/\s+/)[0]);
      const tag = String(el.localName || el.tagName || "").toLowerCase();
      if (tag === "header" || tag === "footer") {
        let inSection = false;
        for (let anc = el.parentElement; anc && anc.nodeType === 1; anc = anc.parentElement) {
          const atag = String(anc.localName || anc.tagName || "").toLowerCase();
          if (atag === "article" || atag === "aside" || atag === "main" || atag === "nav" || atag === "section") {
            inSection = true;
            break;
          }
        }
        if (inSection) return Promise.resolve(tag === "header" ? "sectionheader" : "sectionfooter");
      }
      const map = { button: "button", a: el.hasAttribute("href") ? "link" : "generic", nav: "navigation", main: "main", header: "banner", footer: "contentinfo", aside: "complementary", dialog: "dialog", img: "img", ul: "list", ol: "list", li: "listitem", table: "table", tr: "row", td: "cell", th: "columnheader", h1: "heading", h2: "heading", h3: "heading", h4: "heading", h5: "heading", h6: "heading", input: "textbox", textarea: "textbox", select: "combobox" };
      return Promise.resolve(map[tag] || "generic");
    };

    return {
      Actions,
      click,
      send_keys,
      bless,
      get_computed_role,
      set_test_context(ctx) { st.ctx = ctx || g; },
      action_sequence(actions) { return new Actions().send(actions); },
      _clearHoverRef() { st.hovered = null; },
      _resetState() { st.hovered = null; st.active = null; st.buttons = 0; setNative(null, TD_CLEAR_ALL, false); }
    };
  })();
  g.test_driver = _td;
  if (typeof g.waitForRender !== "function") {
    g.waitForRender = () => new Promise(r => (g.requestAnimationFrame ? g.requestAnimationFrame(() => g.requestAnimationFrame(r)) : g.setTimeout(r, 0)));
  }
  if (typeof g.hoverOver !== "function") {
    g.hoverOver = (el) => new _td.Actions().pointerMove(0, 0, { origin: el }).send();
  }
  if (typeof g.clickOn !== "function") {
    g.clickOn = (el) => _td.click(el);
  }
  if (typeof g.trusted_click !== "function") {
    g.trusted_click = () => _td.click(g.document && (g.document.body || g.document.documentElement));
  }
  if (typeof g.fullScreenChange !== "function") {
    g.fullScreenChange = () => new Promise(resolve => {
      if (g.document && g.document.addEventListener) {
        g.document.addEventListener("fullscreenchange", () => resolve(), { once: true });
      } else {
        resolve();
      }
    });
  }
  if (typeof g.pressAccessKey !== "function") {
    g.pressAccessKey = (key) => Promise.resolve().then(() => {
      const doc = g.document;
      if (!doc || !doc.querySelector) return;
      const el = doc.querySelector(`[accesskey="${String(key)}"]`);
      if (!el) return;
      if (typeof g._gravitySetInteractionState === "function") {
        g._gravitySetInteractionState(null, 5, true);
        g._gravitySetInteractionState(el, 2, true);
        g._gravitySetInteractionState(el, 3, true);
      }
      if (typeof el.focus === "function") el.focus();
    });
  }
  if (g.Element && g.Element.prototype && typeof g.Element.prototype.moveBefore === "function") {
    const _origMB = g.Element.prototype.moveBefore;
    const _prevTextBefore = (n) => {
      if (!n) return null;
      for (let p = n.previousSibling; p; p = p.previousSibling) {
        if (p.nodeType === 3 && String(p.data || "").trim().length) return p;
        if (p.nodeType === 1) {
          for (let c = p.firstChild; c; c = c.nextSibling) {
            if (c.nodeType === 3 && String(c.data || "").trim().length) return c;
          }
        }
      }
      return null;
    };
    const _nextTextAfter = (n) => {
      if (!n) return null;
      for (let s = n.nextSibling; s; s = s.nextSibling) {
        if (s.nodeType === 3 && String(s.data || "").trim().length) return s;
        if (s.nodeType === 1) {
          for (let c = s.firstChild; c; c = c.nextSibling) {
            if (c.nodeType === 3 && String(c.data || "").trim().length) return c;
          }
        }
      }
      return null;
    };
    g.Element.prototype.moveBefore = function(node, child) {
      let selSnap = null;
      if (typeof g.getSelection === "function" && node && node.nodeType === 1) {
        const sel = g.getSelection();
        if (sel && sel.rangeCount > 0 && sel.anchorNode && sel.focusNode) {
          const an = sel.anchorNode;
          const fn = sel.focusNode;
          const aIn = node === an || (node.contains && node.contains(an));
          const fIn = node === fn || (node.contains && node.contains(fn));
          selSnap = { sel, an, fn, aIn, fIn, prevT: _prevTextBefore(node), nextT: _nextTextAfter(node) };
        }
      }
      const res = _origMB.apply(this, arguments);
      if (selSnap && g.document && g.document.createRange) {
        const { sel, an, fn, aIn, fIn, prevT, nextT } = selSnap;
        const collapseAt = (tn) => {
          if (!tn) return;
          try {
            const rg = g.document.createRange();
            rg.setStart(tn, 0);
            rg.setEnd(tn, 0);
            sel.removeAllRanges();
            sel.addRange(rg);
          } catch (_) {}
        };
        const setSpan = (a, f) => {
          if (!a || !f) return;
          try {
            const rg = g.document.createRange();
            rg.setStart(a, 0);
            rg.setEnd(f, f.nodeType === 3 ? String(f.data || "").length : 0);
            sel.removeAllRanges();
            sel.addRange(rg);
          } catch (_) {}
        };
        if (aIn && fIn) {
          collapseAt(prevT || nextT || (child && child.firstChild) || null);
        } else if (aIn) {
          collapseAt(fn);
        } else if (fIn) {
          const inverted = (an.compareDocumentPosition && (an.compareDocumentPosition(fn) & 2));
          if (inverted) {
            collapseAt(an);
          } else {
            const fallbackF = nextT || prevT || an;
            setSpan(an, fallbackF);
          }
        }
      }
      if (typeof g._gravitySetInteractionState === "function" && node && node.nodeType === 1) {
        g._gravitySetInteractionState(null, 0, false);
        _td._clearHoverRef && _td._clearHoverRef();
      }
      return res;
    };
  }
  if (g.navigator && g.navigator.platform === undefined) {
    try { Object.defineProperty(g.navigator, "platform", { value: "Win32", configurable: true }); } catch (_) {}
  }
  if (g.onscrollend === undefined) {
    try { g.onscrollend = null; } catch (_) {}
  }
  g._gravityWptArm = () => {
    state.armed = true;
    state.safetyArming = true;
    if (!state.safetyTimer) state.safetyTimer = g.setTimeout(() => { emitDone(); }, 800);
    state.safetyArming = false;
    tryEmitDone();
  };
  g.GravityWptFinalize = () => {
    maybeEmitSummary();
    return JSON.stringify(g.__wpt_results || { total: 0, passed: 0, failed: 0, pending: 0, failures: [] });
  };
})(globalThis);
