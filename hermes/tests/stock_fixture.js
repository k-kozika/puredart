'use strict';

var calls = 0;
var setterInput = 0;
function update(value) {
  ++calls;
  return value + 1;
}
function callFromJS(value) {
  return globalThis.update(value);
}
function propertyRead(object) {
  return object.value;
}
function propertyWrite(object, value) {
  object.value = value;
  return value;
}
function indexRead(object, key) {
  return object[key];
}
function indexWrite(object, key, value) {
  object[key] = value;
  return value;
}
function fixedIndexRead(object) {
  return object[0];
}
function writeAndCatch(object, value) {
  try {
    object.value = value;
  } catch (_) {
    return value;
  }
  return -1;
}
function getterObject() {
  return { get value() { return helper(); } };
}
function helper() {
  return calls + 1;
}
function throwingObject() {
  return { set value(value) {
    setterInput = value;
    throw Error('fixture setter');
  } };
}
