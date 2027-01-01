'use strict';

(function () {
  const failure = new Error('fixture error');
  function target(value) {
    if (value < 0) throw failure;
    return value + this.bias;
  }
  const object = { method: target, bias: 10 };
  const previouslyCaptured = object.method;
  globalThis.proxyFixture = {
    object,
    failure,
    throughProperty(value) {
      return object.method(value);
    },
    throughCaptured(value) {
      return previouslyCaptured.call(object, value);
    },
    read(target) {
      return target.value;
    },
    write(target, value) {
      target.value = value;
    },
  };
})();
