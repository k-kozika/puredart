import 'dart:ffi';
import 'dart:isolate';

import '../lib/puredart_managed.dart';

typedef _Body = Pointer<NativeFunction<RootedBody>>;
typedef _RunNative = Handle Function(_Body, Handle, Int32, Int32, Bool);
typedef _Run = Object? Function(_Body, Object?, int, int, bool);
typedef _InstallNative = Bool Function(Int64, Int64);
typedef _Install = bool Function(int, int);

final class _Root {
  final String name;

  _Root(this.name);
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

void _exercise(String library, String name) {
  final run = DynamicLibrary.open(
    library,
  ).lookupFunction<_RunNative, _Run>('run_rooted_hook_test');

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
  _check(
    around(root, (_) => rootedHookTarget(3, false), 1, 0, skip: true) == 0,
    'skipped body and post',
  );
  _check(rootedHookTarget(0, false) == 250000, 'unscoped call after the FFI call');
}

Future<void> main(List<String> args) async {
  final [library, start, end] = args;
  final install = DynamicLibrary.open(
    library,
  ).lookupFunction<_InstallNative, _Install>('install_rooted_hook_test');
  _check(
    install(int.parse(start, radix: 16), int.parse(end, radix: 16)),
    'entry and return hook registration',
  );
  await Future.wait([
    Isolate.run(() => _exercise(library, 'one')),
    Isolate.run(() => _exercise(library, 'two')),
  ]);
  _exercise(library, 'main');
  print('PASS Dart rooted entry and post hooks across GC, exceptions and isolates');
}
