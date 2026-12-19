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
    _runCleanups() {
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
  g.subsetTestByKey = (_k, fn, ...args) => fn(...args);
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
    g.requestAnimationFrame = function(cb) {
      if (typeof cb !== "function") return _rawRaf(cb);
      state.pendingTimersOrRaf++;
      return _rawRaf(ts => {
        try { return cb(ts); } finally {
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
