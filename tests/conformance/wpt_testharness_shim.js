(function(g) {
  "use strict";
  if (g.__gravityWptHarnessInstalled) return;
  g.__gravityWptHarnessInstalled = true;

  const state = {
    tests: [],
    pendingAsync: 0,
    promiseChain: Promise.resolve(),
    doneCalled: false,
    explicitDone: false,
    completionCbs: [],
    assertCount: 0,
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
  function assert_throws_dom(name, fn, desc) {
    state.assertCount++;
    let threw = false;
    try { fn(); } catch (e) {
      threw = true;
      if (typeof name === "string" && e && e.name && e.name !== name && (!e.message || !e.message.includes(name))) {
        throw AssertionError((desc ? desc + ": " : "") + "expected DOMException " + name + " got " + e.name);
      }
    }
    if (!threw) throw AssertionError((desc ? desc + ": " : "") + "did not throw DOMException " + name);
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
      try {
        return fn.apply(this_obj || this, args);
      } catch (e) {
        this.status = "FAIL";
        this.message = String(e && e.message ? e.message : e);
        return undefined;
      }
    }
    step_func(fn) {
      const t = this;
      return function(...args) { return t.step(fn, this, ...args); };
    }
    step_func_done(fn) {
      const t = this;
      return function(...args) {
        if (fn) t.step(fn, this, ...args);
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
    }
  }

  function test(fn, name) {
    const t = new TestObj(name);
    state.tests.push(t);
    try {
      fn(t);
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
      try { fn(t); } catch (e) {
        t.status = "FAIL";
        t.message = String(e && e.message ? e.message : e);
        t.done();
      }
    }
    return t;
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

  function maybeEmitSummary() {
    if (state.pendingAsync > 0 && state.explicitDone === false) return;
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

  g.test = test;
  g.async_test = async_test;
  g.promise_test = promise_test;
  g.subsetTest = (fn, ...args) => fn(...args);
  g.subsetTestByKey = (_k, fn, ...args) => fn(...args);
  g.setup = (opts) => { if (opts && typeof opts === "object" && opts.explicit_done) state.explicitDone = true; };
  g.done = () => { state.doneCalled = true; state.explicitDone = false; maybeEmitSummary(); };
  g.step_timeout = (fn, ms) => g.setTimeout(fn, ms || 0);
  g.on_event = (obj, ev, fn) => obj && obj.addEventListener && obj.addEventListener(ev, fn);
  g.add_completion_callback = fn => { if (typeof fn === "function") state.completionCbs.push(fn); };
  g.assert_true = assert_true;
  g.assert_false = assert_false;
  g.assert_equals = assert_equals;
  g.assert_not_equals = assert_not_equals;
  g.assert_in_array = assert_in_array;
  g.assert_array_equals = assert_array_equals;
  g.assert_object_equals = assert_object_equals;
  g.assert_own_property = assert_own_property;
  g.assert_throws_js = assert_throws_js;
  g.assert_throws_dom = assert_throws_dom;
  g.assert_throws_exactly = assert_throws_exactly;
  g.assert_unreached = assert_unreached;
  g.assert_regexp_match = assert_regexp_match;
  g.assert_greater_than = assert_greater_than;
  g.assert_less_than = assert_less_than;
  g.assert_greater_than_equal = assert_greater_than_equal;
  g.assert_less_than_equal = assert_less_than_equal;
  g.assert_implements = assert_implements;
  g.assert_implements_optional = assert_implements_optional;
  if (typeof g.DOMException === "undefined") {
    g.DOMException = class DOMException extends Error {
      constructor(message, name) {
        super(message || "");
        this.name = name || "Error";
      }
    };
  }
  g.GravityWptFinalize = () => {
    maybeEmitSummary();
    return JSON.stringify(g.__wpt_results || { total: 0, passed: 0, failed: 0, pending: 0, failures: [] });
  };
})(globalThis);
