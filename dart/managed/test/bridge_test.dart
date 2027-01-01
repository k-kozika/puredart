import 'dart:ffi';

import '../lib/puredart_managed.dart';

typedef _Dispatch = Pointer<NativeFunction<MutationDispatch>>;
typedef _NativeTest =
    Handle Function(_Dispatch, Int32, IntPtr, Handle, Handle, Handle);
typedef _DartTest =
    Object? Function(_Dispatch, int, int, Object?, Object?, Object?);

final class _Box {
  _Payload? value;
}

final class _Payload {
  final int id;

  _Payload(this.id);
}

final class _Key {
  final int id;

  const _Key(this.id);

  @override
  int get hashCode => 0;

  @override
  bool operator ==(Object other) => other is _Key && other.id == id;
}

void _check(bool ok, String label) {
  if (!ok) throw StateError(label);
}

void _expectError<T extends Object>(void Function() test) {
  try {
    test();
  } on T {
    return;
  }
  throw StateError('Expected $T');
}

@pragma('vm:never-inline')
List<List<int>> _allocate() =>
    List.generate(150000, (i) => <int>[i, i + 1, i + 2]);

void main(List<String> args) {
  final test = DynamicLibrary.open(
    args.single,
  ).lookupFunction<_NativeTest, _DartTest>('mutation_test');

  Object? invoke(int op, Object target, Object? key, Object? value, [int i = 0]) =>
      withManagedMutations((dispatch) => test(dispatch, op, i, target, key, value));

  final field = ManagedField<_Box, _Payload?>((r, v) {
    _check(_allocate().last.length == 3, 'allocate during the native callback');
    r.value = v;
  });
  final box = _Box();
  final list = List<_Payload?>.filled(2, null);
  final map = <_Key, _Payload?>{const _Key(-1): null};

  // Keep the destination containers alive across collections before allocating
  // the objects we will assign. Only the destination retains each payload.
  _check(_allocate().last.length == 3, 'allocate before stores');
  invoke(0, box, field, _Payload(1));
  invoke(1, list, null, _Payload(2), 1);
  invoke(3, map, const _Key(0), _Payload(3));
  _check(invoke(2, map, const _Key(-1), _Payload(4)) == true, 'replace value');
  _check(invoke(2, map, const _Key(-2), null) == false, 'replace leaves absent key alone');
  for (var id = 1; id <= 80; id++) {
    invoke(3, map, _Key(id), _Payload(id + 100));
  }

  _check(_allocate().last[2] == 150001, 'allocate after stores');
  _check(box.value?.id == 1 && list[1]?.id == 2, 'field and list references survive GC');
  _check(map[const _Key(0)]?.id == 3 && map[const _Key(-1)]?.id == 4, 'map references survive GC');
  _check(map.keys.map((key) => key.id).take(3).join(',') == '-1,0,1', 'map insertion order');
  _check((invoke(4, map, const _Key(55), null) as _Payload).id == 155, 'remove returns value');
  _check(!map.containsKey(const _Key(55)) && map.length == 81, 'remove updates hash table');
  invoke(3, map, const _Key(55), null);
  _check(map.containsKey(const _Key(55)) && map.keys.last.id == 55, 'reinsert after deletion');

  _expectError<TypeError>(() => invoke(0, box, field, 'bad'));
  _expectError<TypeError>(() => invoke(1, list, null, 'bad'));
  _expectError<TypeError>(() => invoke(3, map, 'bad', null));
  _expectError<UnsupportedError>(() => invoke(1, const <Object?>[null], null, null));
  _expectError<UnsupportedError>(() => invoke(3, const <Object?, Object?>{}, 1, null));
  _check(box.value?.id == 1 && list[0] == null, 'rejected stores preserve values');
  print('PASS Dart managed field, List and Map mutations');
}
