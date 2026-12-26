(function () {
  'use strict';

  const { apply } = Reflect;
  const { defineProperty, getOwnPropertyDescriptor } = Object;
  const { hasOwnProperty } = Object.prototype;
  const { slice } = Array.prototype;

  function hookMethod(owner, key, observe) {
    if (typeof key !== 'string' && typeof key !== 'symbol') {
      throw new TypeError('The method key must be a string or symbol');
    }
    if (typeof observe !== 'function') {
      throw new TypeError('The call observer must be a function');
    }

    const descriptor = getOwnPropertyDescriptor(owner, key);
    if (!descriptor || !apply(hasOwnProperty, descriptor, ['value']) ||
        typeof descriptor.value !== 'function') {
      throw new TypeError('The method must be an own function-valued data property');
    }
    if (!descriptor.configurable && !descriptor.writable) {
      throw new TypeError('The method property cannot be replaced');
    }

    const original = descriptor.value;
    const wrapped = new Proxy(original, {
      apply(target, receiver, args) {
        const notify = observe;
        if (!notify) return apply(target, receiver, args);

        const call = { receiver, args: apply(slice, args, []) };
        notify({ type: 'call', call });
        let value;
        try {
          value = apply(target, receiver, args);
        } catch (error) {
          notify({ type: 'throw', call, error });
          throw error;
        }
        notify({ type: 'return', call, value });
        return value;
      },
    });

    defineProperty(owner, key, { value: wrapped });
    return function dispose() {
      if (!observe) return false;
      observe = null;
      const current = getOwnPropertyDescriptor(owner, key);
      if (!current || !apply(hasOwnProperty, current, ['value']) || current.value !== wrapped ||
          (!current.configurable && !current.writable)) return false;
      defineProperty(owner, key, { value: original });
      return true;
    };
  }

  if (typeof module === 'object' && module !== null && 'exports' in module) {
    module.exports = hookMethod;
  }
  return hookMethod;
})();
