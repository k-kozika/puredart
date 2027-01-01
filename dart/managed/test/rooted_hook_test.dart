import 'dart:ffi';
import 'dart:isolate';

import '../lib/puredart_managed.dart';

typedef _Body = Pointer<NativeFunction<RootedBody>>;
typedef _RunNative = Handle Function(_Body, Handle, Int32, Int32, Bool);
typedef _Run = Object? Function(_Body, Object?, int, int, bool);
typedef _InstallNative = Bool Function(Int64, Int64, Int64, Int64, Int64, Int64);
typedef _Install = bool Function(int, int, int, int, int, int);
typedef _Dispatch = Pointer<NativeFunction<MutationDispatch>>;
typedef _MutationNative =
    Handle Function(_Dispatch, Int32, IntPtr, Handle, Handle, Handle);
typedef _Mutation =
    Object? Function(_Dispatch, int, int, Object?, Object?, Object?);

final class _Root {
  final String name;
  final entries = <String, _Payload>{};
  _Payload? field;

  _Root(this.name);
}

final class _Payload {
  final String id;

  _Payload(this.id);
}

void _check(bool result, String label) {
  if (!result) throw StateError(label);
}

@pragma('vm:entry-point')
@pragma('vm:never-inline')
int rootedHookTarget(int depth, bool fail) {
  if (depth > 0) return rootedHookTarget(depth - 1, fail) + 1;
  final allocations = List.generate(250000, (i) => <int>[i, i + 1]);
  final count = allocations.last[1];
  if (fail) throw StateError('target exception');
  return count;
}

@pragma('vm:never-inline')
double floatingHookTarget(double value) => value * 2.0 + 0.5;

@pragma('vm:never-inline')
Object taggedHookTarget(bool heap, Object value) => heap ? value : 3;

// Share a call site for both outcomes so AOT cannot specialize the comparison
// for one constant input to taggedHookTarget.
@pragma('vm:never-inline')
bool hasTaggedResult(bool heap, Object value, Object expected) =>
    identical(taggedHookTarget(heap, value), expected);

void _exercise(String library, String name) {
  final native = DynamicLibrary.open(library);
  final run = native.lookupFunction<_RunNative, _Run>('run_rooted_hook_test');
  final mutation = native.lookupFunction<_MutationNative, _Mutation>(
    'mutation_test',
  );

  Object? mutate(int op, Object receiver, Object key, Object? value) =>
      withManagedMutations(
        (dispatch) => mutation(dispatch, op, 0, receiver, key, value),
      );

  T around<T>(
    _Root root,
    T Function(_Root) body,
    int before,
    int post, {
    bool skip = false,
  }) => withRootedInvocation(
    root,
    body,
    (callback, root) => run(callback, root, before, post, skip),
  );

  final root = _Root(name);
  final result = around(root, (receiver) {
    _check(rootedHookTarget(2, false) == 250002, 'outer body');
    final inner = _Root('$name-inner');
    final nested = around(inner, (receiver) {
      _check(rootedHookTarget(1, false) == 250001, 'nested body');
      return receiver;
    }, 2, 2);
    _check(identical(nested, inner), 'nested root identity');
    try {
      around(inner, (_) => rootedHookTarget(1, true), 2, 0);
      throw StateError('missing target exception');
    } on StateError catch (error) {
      _check(error.message == 'target exception', 'exception propagation');
    }
    _check(rootedHookTarget(0, false) == 250000, 'restored outer scope');
    return receiver;
  }, 4, 4);
  _check(identical(result, root) && result.name == name, 'outer root identity');

  // The FFI runner has checked the return hooks and released their scope.
  // Mutate the returned root at a regular FFI boundary, after the collections
  // inside the target. Only the destination retains each stored payload.
  final field = ManagedField<_Root, _Payload>((receiver, value) {
    receiver.field = value;
  });
  mutate(0, result, field, _Payload('$name-field'));
  mutate(3, result.entries, 'kept', _Payload('$name-kept'));
  mutate(3, result.entries, 'removed', _Payload('$name-removed'));

  _check(
    around(root, (_) => rootedHookTarget(3, false), 1, 0, skip: true) == 0,
    'skipped body and post',
  );
  _check(rootedHookTarget(0, false) == 250000, 'collect after the writes');
  _check(root.field?.id == '$name-field', 'barrier preserves the new field');
  _check(root.entries['kept']?.id == '$name-kept', 'insert survives collection');
  final removed = mutate(4, result.entries, 'removed', null) as _Payload;
  _check(removed.id == '$name-removed', 'delete returns the inserted reference');
  _check(rootedHookTarget(0, false) == 250000, 'collect after deletion');
  _check(root.entries.keys.single == 'kept', 'deletion leaves the other entry');
  _check(root.entries['kept']?.id == '$name-kept', 'other entry survives GC');
}

Future<void> main(List<String> args) async {
  final [library, start, end, fpStart, fpEnd, taggedStart, taggedEnd] = args;
  final sample = _Root('tagged return');
  _check(floatingHookTarget(2.0) == 4.5, 'unhooked floating-point result');
  _check(identical(taggedHookTarget(true, sample), sample), 'unhooked heap result');
  final install = DynamicLibrary.open(
    library,
  ).lookupFunction<_InstallNative, _Install>('install_rooted_hook_test');
  _check(
    install(
      int.parse(start, radix: 16),
      int.parse(end, radix: 16),
      int.parse(fpStart, radix: 16),
      int.parse(fpEnd, radix: 16),
      int.parse(taggedStart, radix: 16),
      int.parse(taggedEnd, radix: 16),
    ),
    'entry and return hook registration',
  );
  _check(
    floatingHookTarget(3.0) == 10.25,
    'replace unboxed floating-point result',
  );
  _check(
    hasTaggedResult(true, sample, 19),
    'replace tagged object result',
  );
  _check(
    hasTaggedResult(false, sample, 3),
    'leave the original Smi result',
  );
  print('PASS Dart AOT floating-point and tagged result replacement');
  await Future.wait([
    Isolate.run(() => _exercise(library, 'one')),
    Isolate.run(() => _exercise(library, 'two')),
  ]);
  _exercise(library, 'main');
  print('PASS Dart rooted entry and post hooks across GC, exceptions and isolates');
  print('PASS Dart post-hook reference write, Map insertion and Map deletion');
}
