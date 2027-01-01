declare function hookMethod(
  owner: object,
  key: string | symbol,
  observe: (event: hookMethod.MethodEvent) => void,
): () => boolean;

declare namespace hookMethod {
  interface MethodCall {
    receiver: unknown;
    args: unknown[];
  }

  type MethodEvent =
    | { type: 'call'; call: MethodCall }
    | { type: 'return'; call: MethodCall; value: unknown }
    | { type: 'throw'; call: MethodCall; error: unknown };

  function wrapCall<Receiver, Args extends unknown[], Result>(
    target: (this: Receiver, ...args: Args) => Result,
    before: (call: { receiver: Receiver; args: Args; skip(value: Result): void }) => void,
  ): (this: Receiver, ...args: Args) => Result;

  interface PropertyAccess {
    key: string | symbol;
    receiver: unknown;
    value: unknown;
    replace(value: unknown): void;
  }

  function watchProperties<T extends object>(
    target: T,
    callbacks: {
      read?: (access: PropertyAccess) => void;
      write?: (access: PropertyAccess) => void;
    },
  ): T;
}

export = hookMethod;
