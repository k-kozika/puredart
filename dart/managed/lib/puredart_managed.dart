import 'dart:ffi';

/// The ABI of the dispatcher borrowed by puredart::managed::Mutations.
typedef MutationDispatch = Handle Function(Uint32, IntPtr, Handle, Handle, Handle);

/// The ABI of the Dart body borrowed by puredart::managed::RootedInvocation.
typedef RootedBody = Handle Function(Handle);

/// Runs [body] with an application-selected [root] through a synchronous,
/// non-leaf FFI call. Native code must invoke the callback once on the
/// same thread and return its handle unchanged, including on Dart errors.
/// Both handles and the callback pointer are borrowed until the call returns.
T withRootedInvocation<R, T>(
  R root,
  T Function(R root) body,
  Object? Function(Pointer<NativeFunction<RootedBody>> body, R root) invoke,
) {
  final callable = NativeCallable<RootedBody>.isolateLocal(
    (Object? value) => body(value as R),
  );
  try {
    return invoke(callable.nativeFunction, root) as T;
  } finally {
    callable.close();
  }
}

/// An AOT-visible setter selected by the application for an instance field.
final class ManagedField<R extends Object, V> {
  final void Function(R receiver, V value) _set;

  const ManagedField(this._set);

  void _assign(Object? receiver, Object? value) {
    _set(receiver as R, value as V);
  }
}

/// Runs one synchronous, non-leaf Dart-to-native FFI call with a dispatcher
/// local to the calling isolate. Native code borrows the pointer and all
/// Dart handles until the call returns.
T withManagedMutations<T>(
  T Function(Pointer<NativeFunction<MutationDispatch>> dispatch) invoke,
) {
  final callable = NativeCallable<MutationDispatch>.isolateLocal(_mutate);
  try {
    return invoke(callable.nativeFunction);
  } finally {
    callable.close();
  }
}

Object? _mutate(
  int operation,
  int index,
  Object? receiver,
  Object? key,
  Object? value,
) {
  switch (operation) {
    case 0:
      (key as ManagedField<Object, Object?>)._assign(receiver, value);
      return null;
    case 1:
      (receiver as List<Object?>)[index] = value;
      return null;
    case 2:
      final map = receiver as Map<Object?, Object?>;
      if (!map.containsKey(key)) return false;
      map[key] = value;
      return true;
    case 3:
      (receiver as Map<Object?, Object?>)[key] = value;
      return null;
    case 4:
      return (receiver as Map<Object?, Object?>).remove(key);
    default:
      throw ArgumentError.value(operation, 'operation');
  }
}
