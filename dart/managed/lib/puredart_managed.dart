import 'dart:ffi';

/// The ABI of the dispatcher borrowed by puredart::managed::Mutations.
typedef MutationDispatch = Handle Function(Uint32, IntPtr, Handle, Handle, Handle);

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
