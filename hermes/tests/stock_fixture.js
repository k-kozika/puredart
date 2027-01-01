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

var skippedBodies = 0;
function skipValue(replacement) {
  ++skippedBodies;
  return 'original';
}
function skipReceiver() {
  ++skippedBodies;
  return -1;
}
function booleanResult(input) {
  return input === 7;
}
function stringResult(replacement) {
  return 'original string';
}
function objectResult(replacement) {
  return {original: true};
}
function numberOnlyResult() {
  return 'number-only';
}
function keepReturnedObject() {
  return globalThis.objectResult({marker: 73});
}

var preparedSkipBodies = 0;
function skipPreparedString() {
  ++preparedSkipBodies;
  return 'skip string baseline';
}
function skipPreparedObject() {
  ++preparedSkipBodies;
  return 'skip object baseline';
}
function returnPreparedString() {
  return 'return string baseline';
}
function returnPreparedObject() {
  return {original: 'return object baseline'};
}
function callPreparedFromJS() {
  return globalThis.returnPreparedObject();
}
