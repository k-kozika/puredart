"use strict";
globalThis.effects = 0;
globalThis.change = function change(n, b, z, u) {
  if (b && z === null && u === undefined) return n + 1;
  return -1;
};
globalThis.callChange = function callChange() {
  const change = globalThis.change;
  return change(5, false, undefined, null);
};
globalThis.skip = function skip() {
  globalThis.effects += 1;
  return -1;
};
globalThis.callSkip = function callSkip() { return globalThis.skip(); };
globalThis.twinA = function twinA(n) { return n + 1; };
globalThis.twinB = function twinB(n) { return n + 1; };
globalThis.recur = function recur(n) {
  return n <= 0 ? 0 : globalThis.recur(n - 1) + 1;
};
globalThis.fails = function fails() { throw 47; };
globalThis.catchFailure = function catchFailure() {
  try { globalThis.fails(); } catch (e) { return e; }
};
globalThis.Construct = function Construct(n) { this.n = n; };
globalThis.props = function props(obj) { return obj.x + this.x + obj["値"]; };
globalThis.prepareProps = function prepareProps() {
  const obj = Object.create({ inherited: 1 });
  obj.x = 2;
  obj["値"] = 3;
  Object.defineProperty(obj, "immutable", {value: true});
  Object.defineProperty(obj, "accessor", {get() { globalThis.effects += 1; return 5; }});
  obj.child = null;
  globalThis.heldProps = obj;
};
globalThis.callProps = function callProps() {
  const obj = globalThis.heldProps;
  const proxy = new Proxy({}, {get() { globalThis.effects += 1; }});
  const nested = { value: 98 };
  const value = globalThis.props.call({x: 4}, obj, [7], proxy, nested,
                                     Object.preventExtensions({}));
  const added = Object.getOwnPropertyDescriptor(obj, "newChild");
  if (obj.child !== nested || !added || added.value !== nested ||
      !added.writable || !added.enumerable || !added.configurable ||
      obj["新"] !== 12.125 || obj.x !== 7.5) return -1;
  return value;
};
globalThis.checkHeldProps = function checkHeldProps() {
  const obj = globalThis.heldProps;
  return obj.child.value === 98 && obj.newChild === obj.child && obj["新"] === 12.125;
};
globalThis.primitiveReceiver = function primitiveReceiver() { return this; };
globalThis.observedGenerator = function* observedGenerator() {
  yield 41;
  return 42;
};
globalThis.callObservedGenerator = function callObservedGenerator() {
  const generator = globalThis.observedGenerator();
  return generator.next().value + generator.next().value;
};
