'use strict';

(function () {
  function check(condition, label) {
    if (!condition) throw new Error(label);
  }

  const { object, failure, throughProperty, throughCaptured } = proxyFixture;
  const original = object.method;
  const originalDescriptor = Object.getOwnPropertyDescriptor(object, 'method');
  const events = [];
  const dispose = hookMethod(object, 'method', (event) => events.push(event));
  const proxy = object.method;
  const wrappedDescriptor = Object.getOwnPropertyDescriptor(object, 'method');
  check(proxy !== original && wrappedDescriptor.enumerable === originalDescriptor.enumerable &&
    wrappedDescriptor.writable === originalDescriptor.writable &&
    wrappedDescriptor.configurable === originalDescriptor.configurable, 'property attributes');

  check(throughProperty(7) === 17, 'JS-to-JS normal return');
  const [call, returned] = events;
  check(events.length === 2 && call.type === 'call' && returned.type === 'return' &&
    call.call === returned.call && call.call.receiver === object && call.call.args[0] === 7 &&
    returned.value === 17, 'call and normal return events');
  check(throughCaptured(8) === 18 && events.length === 2, 'alias captured before installation');
  let thrown;
  try {
    throughProperty(-1);
  } catch (error) {
    thrown = error;
  }
  const [, , failing, failed] = events;
  check(thrown === failure && events.length === 4 && failing.type === 'call' &&
    failed.type === 'throw' && failed.error === failure && failed.call === failing.call,
    'original exception and throw event');

  check(dispose() && !dispose() && object.method === original, 'restore the original binding once');
  check(throughProperty(9) === 19 && proxy.call(object, 10) === 20 && events.length === 4,
    'stop observing property and saved proxy after disposal');

  const count = () => events.push('unexpected');
  const disposeReplaced = hookMethod(object, 'method', count);
  const replaced = object.method;
  const replacement = () => 42;
  object.method = replacement;
  check(!disposeReplaced() && object.method === replacement && replaced.call(object, 1) === 11 &&
    events.length === 4, 'disposal preserves an application replacement');

  const locked = { method() { return 6; } };
  const disposeLocked = hookMethod(locked, 'method', count);
  Object.freeze(locked);
  check(!disposeLocked() && locked.method() === 6 && events.length === 4,
    'a frozen binding can still stop observing');

  const depths = [];
  const recursive = { run(n) { return n > 0 ? this.run(n - 1) + 1 : 0; } };
  const disposeRecursive = hookMethod(recursive, 'run', (event) => {
    depths.push([event.type, event.call.args[0]]);
  });
  check(recursive.run(1) === 1 && JSON.stringify(depths) ===
    '[["call",1],["call",0],["return",0],["return",1]]', 'nested JS-to-JS events');
  check(disposeRecursive(), 'restore recursive method');

  let getterReads = 0;
  const accessor = { get method() { ++getterReads; return original; } };
  for (const rejected of [accessor, Object.create(object), Object.freeze({ method: original })]) {
    let rejectedError;
    try {
      hookMethod(rejected, 'method', count);
    } catch (error) {
      rejectedError = error;
    }
    check(rejectedError instanceof TypeError && getterReads === 0, 'reject an unsupported binding');
  }

  const argMethod = { read(value) { return value; } };
  const disposeArgs = hookMethod(argMethod, 'read', (event) => {
    if (event.type === 'call') event.call.args[0] = 99;
  });
  check(argMethod.read(5) === 5 && disposeArgs(), 'observed argument slots are a copy');

  const symbol = Symbol('method');
  const withSymbol = Object.defineProperty({}, symbol, {
    configurable: true,
    value() { return 15; },
  });
  const observerError = new Error('observer error');
  const observerEvents = [];
  const disposeSymbol = hookMethod(withSymbol, symbol, (event) => {
    observerEvents.push(event.type);
    if (event.type === 'return') throw observerError;
  });
  let observerThrown;
  try {
    withSymbol[symbol]();
  } catch (error) {
    observerThrown = error;
  }
  check(observerThrown === observerError && observerEvents.join(',') === 'call,return' &&
    disposeSymbol() && !Object.getOwnPropertyDescriptor(withSymbol, symbol).writable,
    'observer errors propagate and the read-only symbol binding is restored');

  const builtins = [];
  const disposeApply = hookMethod(Reflect, 'apply', (event) => builtins.push(event.type));
  const disposeSlice = hookMethod(Array.prototype, 'slice', (event) => builtins.push(event.type));
  try {
    check(Reflect.apply((value) => value * 2, null, [2]) === 4 &&
      [7, 8].slice(1)[0] === 8 && builtins.join(',') === 'call,return,call,return',
      'observing builtins used by the observer');
  } finally {
    disposeSlice();
    disposeApply();
  }

  const { wrapCall, watchProperties } = hookMethod;
  let runs = 0;
  function compute(value) {
    ++runs;
    return this.bias + value;
  }
  const wrapped = wrapCall(compute, ({ receiver, args, skip }) => {
    check(receiver === object, 'before receiver');
    if (args[0] === 0) skip(undefined);
    else args[0] *= 2;
  });
  check(wrapped.call(object, 3) === 16 && runs === 1, 'before replaces argument');
  check(wrapped.call(object, 0) === undefined && runs === 1, 'skip undefined avoids side effects');

  const { read, write } = proxyFixture;
  const key = Symbol('watched');
  const target = { value: 1, [key]: 3 };
  const accesses = [];
  const watched = watchProperties(target, {
    read(access) {
      accesses.push(['read', access.key, access.receiver, access.value]);
      if (access.key === 'value') access.replace(access.value + 100);
    },
    write(access) {
      accesses.push(['write', access.key, access.receiver, access.value]);
      if (access.key === 'value') access.replace(access.value * 2);
    },
  });
  // Warm the same bytecode sites on ordinary objects and then access a proxy.
  for (let i = 0; i < 16; ++i) {
    write(target, i);
    check(read(target) === i, 'ordinary property access');
  }
  write(watched, 4);
  check(read(watched) === 108 && read(target) === 8 && watched[key] === 3,
    'property replacement at warmed sites and symbol read');
  check(accesses.length === 3 && accesses[0][2] === watched && accesses[0][3] === 4 &&
    accesses[1][3] === 8 && accesses[2][1] === key, 'property access events');
  const clear = watchProperties({ value: 1 }, { write(access) { access.replace(undefined); } });
  write(clear, 2);
  check(read(clear) === undefined && 'value' in clear, 'replace a write with undefined');

  const proto = {
    get value() { return this.saved; },
    set value(value) { this.saved = value; },
  };
  const instance = watchProperties(Object.create(proto), {
    write(access) {
      if (access.key === 'value') access.replace(6);
    },
  });
  write(instance, 1);
  check(read(instance) === 6 && instance.saved === 6, 'inherited accessor receiver');

  const array = watchProperties([1], { write(access) {
    if (access.key === '1') access.replace(10);
  } });
  array[1] = 2;
  check(array[1] === 10 && array.length === 2, 'array index replacement');
  const frozen = watchProperties(Object.freeze({ value: 1 }), { read(access) { access.replace(2); } });
  let invariantError;
  try {
    read(frozen);
  } catch (error) {
    invariantError = error;
  }
  check(invariantError instanceof TypeError, 'frozen data invariant');

  return 'method events, before/skip, and property reads and writes through proxies';
})();
