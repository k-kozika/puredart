# purehermes

C++17 Android ARM64 hooks for the Hermes interpreter. It shares
`purenative::core` with the Dart adapter and has no dependency on Dart, Blutter,
Frida, Rust, or React Native at runtime.

The supported HBC readers are **96, 97, 98, 99**. Native hook support is selected
by an **exact ELF Build ID**, not by the HBC number. `profiles/` records four
optimized source builds in each of two ELF alignment configurations and the
original HBC99 pwnme Maven runtime. Other builds require their own reviewed and
device-tested profile.
No HBC translation, source changes, APK repacking, or bytecode writes are used.

## Build and use

```cmake
add_subdirectory(path/to/puredart/hermes purehermes_build)
target_link_libraries(my_payload PRIVATE purehermes::core)
```

Adding `native/`, `dart/`, and `hermes/` in either native-first or adapter-first
order reuses `purenative::core`. `PUREHERMES_ENABLE_RUNTIME_HOOKS=OFF` builds only
the reader and configuration interface. Unsupported platforms return
`InstallState::unsupported`. `PUREHERMES_BUILD_TESTS` and
`PUREHERMES_BUILD_TOOLS` default on for a standalone host project.

Inspect an unchanged bundle and export a named function selector:

```sh
cmake -S hermes -B build/hermes -G Ninja
cmake --build build/hermes
build/hermes/purehermes-meta original.hbc
build/hermes/purehermes-meta original.hbc --emit counter_meta.h \
  --function 8245 --alias counter_updater
```

The generated header owns a copy of the original HBC and exports
`purehermes_generated::bundle()` and `purehermes_generated::counter_updater`.
Use `--string ID --alias NAME` instead to export a `StringSelector`.
`--function-name NAME` and `--string-value TEXT` select unique exact matches.
Repeat selectors with their own `--alias` to emit them together in one header,
sharing a single unchanged HBC copy. Aliases must be unique non-reserved C++
identifiers; keywords, generated symbol names and implementation-reserved names
(such as `__name` or `_Name`) are rejected. Inspection
lists function IDs, body offsets, all normal return positions, strings, and
string references in instructions and object/array literals. Duplicate function
names are rejected by `Bundle::function(name)`; use the explicit ID in that case.

### Metadata-only headers (no embedded HBC)

The default `--emit` header embeds a copy of the unchanged HBC for `Bundle`.
For large stock React Native bundles that copy is unnecessary in the payload.
Use `--emit-metadata` to emit compact hook metadata without HBC bytes:

```sh
build/hermes/purehermes-meta index.android.bundle \
  --emit-metadata moshi_meta.h \
  --string-value isPremium --alias is_premium \
  --function 0 --alias global_scope
```

```cpp
#include "moshi_meta.h"
purehermes::HookPlan plan(purehermes_generated::metadata());
plan.on_return(purehermes_generated::global_scope, [](purehermes::ReturnContext& c) {
    c.set_result(true);
}, purehermes::ReturnOptions{false, true});
```

The metadata header records the HBC version, byte length, SHA-256 digest,
`Ret` opcode, per-function offsets/sizes for the whole bundle, and only the
selected function records (returns, kind, branch-to-entry flag, property layout)
and string values. Function 0 is included automatically so `map_literal` can
verify the bundle. When a `RuntimeModule` first binds, the runtime verifies the
running HBC bytes with the recorded length and SHA-256 digest instead of
comparing against an owned copy; no HBC copy is kept in the payload or
`HookPlan`.

Property hooks require `--properties`, which precomputes and includes the
property-hook layout for every function that has hookable property instructions
(`properties_complete = 1`). Without `--properties`, `watch_properties()` is
rejected. Metadata mode supports `on_return`, `before`, `map_literal`, and
`watch_properties` (with `--properties`) just like the `Bundle` constructor;
`enable_prepared_values()` still takes the separate small probe `Bundle`.

```cpp
#include <purehermes/purehermes.h>
#include "counter_meta.h"

purehermes::HookPlan plan(purehermes_generated::bundle());
plan.on_return(purehermes_generated::counter_updater,
    [](purehermes::ReturnContext& context) {
        context.set_number(context.number() + 9);
    });
// The original updater adds 1; its normal numeric result is adjusted by 9.
// Optionally map the demo's literal string ID, including all shared uses:
plan.map_literal({1389}, "+10");
auto result = plan.install(purehermes::module_at(observed_hermes_base));
```

The loader must call `install` **before the target bundle executes**. Module
polling cannot guarantee catching its first execution. The demo loader preloads
the payload outside the loader notification and installs the native hooks when
the VM appears. Injecting at an already-running bundle is unsupported; there is
no retroactive cache or UI rewrite.

After successful installation, the plan, callbacks, bundle copy, and replacement
strings are owned until process exit. The payload's shared library must also
remain loaded. Destroying the local `HookPlan` does not remove hooks. Callback
captures must own their state; do not capture local references that will expire.

`InstallResult` reports `installed`, `unsupported`, `rejected`, or
`protection_error`. Inspect `hooks_active` before unloading a payload: a
protection restoration failure can leave live, tracked hooks even though the
result's boolean conversion is false. Use process termination for removal;
live unhook is deliberately not provided.

## Callback and value contract

- Callbacks run on the VM thread, once per matching normal numeric return.
  They can read/replace an HV64 JavaScript Number, including infinity and NaN.
  Other return types are left untouched and do not invoke the callback.
  Multiple Runtime instances can invoke the same callback concurrently; protect
  any shared mutable captures yourself.
- VM exceptions propagate normally and do not invoke a normal-return callback.
  A C++ callback exception is contained; the original VM result is retained.
- Keep callbacks bounded. Do not re-enter the VM, allocate in its GC heap, or
  keep VM pointers across callbacks. Native recursion into dispatch is guarded.
- Matching uses both the return IP and actual CodeBlock identity. Different
  functions can share identical bytecode. Old VM profiles decode the runtime's
  XOR-protected CodeBlock pointer; newer ones use plain pointers.
- RuntimeModule destruction invalidates its bindings. Runtime recreation is
  tested; lazy source compilation, debugger bytecode changes, hot reload,
  generators/async completion hooks, native functions and JIT execution are
  outside this callback contract. See the stock dispatch profile below for
  before, skip and property hooks.
- At most eight VM modules can be installed per process, with one immutable
  plan per module. Configure all desired selectors in that plan before installing.
- `map_literal` supports ASCII non-identifier string IDs before first use.
  It changes **every use of that ID in the matched module**, not a single JSX
  property. Identifier IDs are rejected because the VM imports them earlier.
  Static payload-owned storage satisfies lazy identifier lifetime requirements.
- The reader bounds-checks tables, overflow headers, instructions and literal
  buffers, and never guesses the nearest HBC format. This initial reader accepts
  complete buffers whose length matches the declared HBC length (no epilogue).

## Version data and profiles

`tools/generate_formats.py` uses a checked-in preprocessor adapter on the pinned
official `BytecodeList.def`, and extracts packed fields from the matching format
header.
The generated tables and `formats.lock.json` contain no hermes-dec code or
Python opcode modules. Meta's MIT notice is in `third_party/HERMES-LICENSE`.
The normal build is offline and uses the checked-in C++ tables.

The four official commits are locked only in `src/formats.lock.json`, together
with the repository, Ret opcode, and opcode count. No per-file checksums are stored. Sources,
compilers and VMs are cached under `build/hermes-toolchains/<HBC>/<commit>/`.
Version differences include function field widths,
overflow-header offsets, frame layouts, byte-string versus undefined literal
encoding, native ABI signatures and XOR-protected pointers; they are not one
`version >= 97` branch. The interface remains the same across all four.

Extract a candidate profile from an unstripped Android ARM64 ELF:

```sh
uv run --locked python hermes/tools/profile.py libhermesvm-unstripped.so 99 build/profile.json \
  --llvm /path/to/ndk/toolchains/llvm/prebuilt/HOST_TAG/bin
```

This requires `pyelftools`. Shared ELF/DWARF operations are provided by
[`../tools/hooktools`](../tools/README.md). The extractor obtains symbols, GNU Build ID, entry
instructions, dispatch relocations, Ret register operands and member offsets.
It rejects ambiguous/missing information. Only move a candidate into `profiles/`
after inspecting its disassembly and passing device tests. Same-HBC custom builds
are not automatically trusted. Explicit profiles can be supplied to
`install(module, profile)` for testing. Regenerate embedded profiles with:

```sh
uv run --locked python hermes/tools/generate_profiles.py hermes/profiles hermes/src/profiles.inc
```

### Inspect a stripped VM

Use the scanner with an APK containing `assets/index.android.bundle` and one
of `lib/arm64-v8a/libhermes.so` or `lib/arm64-v8a/libhermesvm.so`.
The HBC header selects the opcode layout. For a standalone ELF, pass its HBC
bundle with `--hbc`, or specify the known bytecode version with `--version`.

```sh
uv run --locked python hermes/tools/scan_profile.py app.apk > scan.json
uv run --locked python hermes/tools/scan_profile.py libhermesvm.so --hbc index.android.bundle
```

The scanner reads load segments and RELA, RELR, or Android APS2 RELA
relocations. It looks for a relocated table of the expected length, an
`ADR` or adjacent `ADRP` and `ADD` materialization, and an opcode byte load
followed by an indexed table load feeding `BR`. At the Ret slot it looks for a
byte load from `[IP,#1]` that feeds an indexed frame load without an
intervening write to the index. The report
includes addresses of the matching instructions and the registers at the loads.
It uses the ELF Build ID as identity and never consults a table of known builds.

A zero exit code means the scanner found one table with one supported Ret
instruction sequence. With multiple candidates, a missing match, or an
unsupported input, the command exits nonzero. The JSON report lists any
detected candidates and fields that still need verification. In particular,
the frame and IP registers at the load sites require verification at handler
entry before use by the runtime adapter.
The scanner expects little-endian ARM64 ELF and the computed-goto interpreter.
Optimizations that separate table address materialization from the dispatch block
or change the Ret sequence can require additional patterns.

For HBC 96, the Hermes `0.17.0` Android ARM64 release produced the same
dispatch and Ret diagnostic after removal of the section headers. For HBC 97,
the pinned Android ARM64 VM built with NDK 27.1.12297006 produced matching
diagnostics from stripped and sectionless copies. The detected table address
and Ret slot matched the table symbol and relocation in the unstripped build.
The stripped HBC 97 library ran the original fixture through JSI on Android 15
with 16 KiB pages. These checks cover diagnostic scanning and baseline VM
execution. Complete stripped profiles for the locked HBC 96/97 builds were
also compared with the symbol/DWARF extractor and matched all profile fields.
Those old-ABI profiles include the runtime module offset and pointer
encryption key offset derived from the destructor and Call handler, plus the
frame argument layout when the `LoadParam` sequence is verified.

### Observing arguments at return

For a profile with a verified `arguments` layout, opt in to primitive snapshots
with the third argument to `on_return()`:

```cpp
plan.on_return({function_id}, [](purehermes::ReturnContext& context) {
    const auto first = context.argument(0);
    const auto receiver = context.this_value();
}, purehermes::ReturnOptions{true});
```

`argument_count()` reports the number of explicit arguments at normal numeric
return. Arguments and `this` are copied as Number, bool, null or undefined,
with no VM pointers retained. Unsupported values and out-of-range indexes
return an empty optional. The stripped-ELF tool verifies optional frame
offsets from the `LoadParam` interpreter handler. A plan that requests these
snapshots requires this extra evidence in its profile.

### Generate a complete profile from stripped ELF

```sh
uv run --locked python hermes/tools/scan_profile.py app.apk --emit-profile profile.json
uv run --locked python hermes/tools/scan_profile.py libhermesvm.so --emit-profile profile.json
```

For recognized builds, the command writes the full `RuntimeProfile` as JSON
and writes `profile.h` with a `generated_profile()` function. Supply its result
to `plan.install(module, generated_profile())`. With a standalone ELF, the
command requires exactly one supported bytecode layout to match. `--hbc` or
`--version` can constrain the search. Failed checks return a nonzero exit
status and leave output files untouched. The JSON report on stdout identifies
the failure or lists the instructions and calls that supported the profile.

Complete generation supports the reviewed Android ARM64 release code shapes
from HBC 96 and 97 plus `com.facebook.hermes:hermes-android:250829098.0.19`
and `260318099.0.9` for HBC 98 and 99. The matcher uses function-body
fingerprints that omit linker address immediates, plus the ASCII registration
call chain and the interpreter's Ret, Call and closure environment handlers.
HBC 96/97 inlines string mapping, uses direct CodeBlock factory returns,
registers lazy strings without a Runtime argument, and decodes CodeBlock
pointers with the runtime's XOR key; the scanner verifies those distinct
paths and derives the module runtime and key offsets from the matching
instructions. All addresses, member offsets and entry instructions come from
the input. The Build ID is carried into the generated profile for runtime
identity checks. Profile generation uses no symbol, debug information, or
Build ID catalog. Compiler and VM changes that alter a reviewed instruction
sequence are rejected. Other HBC 96–99 code shapes can still use the
diagnostic scan. For example, the HBC 99 Android debug build
`260318099.0.5` matched the diagnostic scan. Complete generation rejected it
because it could not verify the IP register at Ret handler entry, and produced
neither output file.

The ARM64 runtime harness was exercised against the generated profiles with the
checked-in HBC fixtures, including numeric returns, ASCII string replacement
and preserved HBC bytes. ARM64 emulation ran the release ELF from HBC 98 Maven
builds `250829098.0.18` and `250829098.0.19`. The generated HBC 99 profile for
`260318099.0.9` also passed in an emulated ARM64 guest using Android 27 ART.
The three generated profiles matched the symbol/DWARF extractor on all fields.
Additional release builds `250829098.0.10`, `260318099.0.0`, and
`260318099.0.8` also matched the oracle on all 22 fields, including when
the analysis input had its section headers removed. Their original stripped
libraries passed the runtime harness on Android 15 with 16 KiB pages.

The release test's `org.purehermes.test.MainActivity` also has a command-line
entry point for guests with ART and no activity manager. With `classes.dex`,
the ARM64 native libraries and a matching fixture available inside the guest,
set `LD_LIBRARY_PATH` to the library directory and run:

```sh
dalvikvm64 -cp classes.dex org.purehermes.test.MainActivity /path/to/fixture.hbc
```

For a reviewed HBC 96–99 build with debug information, the device harness
can generate an ELF fixture with the entire section table removed. It derives
the runtime profile from that fixture, compares the result with an independent
symbol/DWARF extraction, and verifies a loadable stripped copy with the
same profile for packaging. The loadable copy keeps the section headers
required by Android's linker. Run the harness with a matching toolchain:

```sh
uv run --locked --group build python hermes/tools/device_suite.py \
  --versions 96 97 98 99 --stripped-profile
```

The stripped-ELF fixture tests use the NDK LLVM tools on `PATH`.

```sh
uv run --locked python hermes/tests/test_scan_profile.py
```

## Load-triggered installation with dlopen hooks

`purehermes::bootstrap(ModuleLoadCallback)` installs a native watcher for
`libhermesvm.so` / `libhermes.so` so a payload loaded early in the app process
can install its `HookPlan` synchronously when the Hermes library is mapped,
before the app can hand the bundle to the VM:

```cpp
#include <purehermes/purehermes.h>

static void on_hermes(uintptr_t base) {
    purehermes::HookPlan plan(purehermes_generated::metadata());
    // configure callbacks and selectors...
    plan.install(purehermes::module_at(base), generated_profile());
}

extern "C" bool configure() {
    return purehermes::bootstrap(on_hermes);
}
```

On Android ARM64 the watcher locates `libdl.so`, patches its GOT entries for
`__loader_dlopen` and `__loader_android_dlopen_ext`, and checks
`dl_iterate_phdr` after each successful call. The callback runs once on the
loading thread inside the `dlopen` call that mapped the library. If Hermes is
already mapped when `bootstrap()` is called, the callback runs immediately.
Only one watcher can be active per process; construction or host builds without
runtime hooks return `false`. The `libdl.so` GOT layout is Android bionic
specific and should be rechecked on new platform versions.

## Native before, skip and property hooks on a stock VM

Generate a profile from the APK that contains the stock Android ARM64 VM and
the HBC bundle. The scanner supports verified interpreter shapes for HBC 96
through 99 and writes the ELF Build ID it finds in the APK.

```sh
uv run --locked python hermes/tools/scan_profile.py app.apk \
  --require-dispatch --emit-profile build/profile.json
```

`--require-dispatch` fails if the scanner cannot verify the dispatch layout.
The scanner derives argument slots from `LoadParam`, the constructor slot
from `GetNewTarget`, and the Runtime register from the frame restoration
sequence in `Ret`. The generated profile records a fingerprint of the
relocated table targets and their entry instructions. The installer checks
the Build ID and recomputes the fingerprint before publishing the hooks.
Use the JSON and header only when the command succeeds.

```cpp
#include "profile.h"

purehermes::HookPlan plan(bundle);
plan.before({bundle.function("update").id}, [](purehermes::BeforeContext& call) {
    if (auto value = call.argument(0); value && std::holds_alternative<double>(*value)) {
        const auto number = std::get<double>(*value);
        if (number < 0) call.skip(0.0);
        else call.set_argument(0, number + 9);
    }
});
const auto id = bundle.function("readCounter").id;
plan.watch_properties([id](purehermes::PropertyContext& access) {
    if (access.function_id() == id &&
        access.operation() == purehermes::PropertyContext::Operation::read) {
        access.replace(10.0);
    }
});
auto result = plan.install(module, generated_profile());
```

- The function entry hook runs before parameter loads for ordinary JS and JSI
  calls. It supports replacement with a Number, Boolean, null or undefined.
  A skip returns through the VM's own `Ret` path and omits the body and
  `on_return`. Use `skip(true)` for a Boolean or `skip_from(0)` for a
  string or object held by the first argument. Passing `std::nullopt`
  to `skip_from` selects the receiver.
  The selector must have a valid `Ret` and an entry that cannot be revisited
  by a bytecode branch. Constructors and generator frames are outside the
  before-hook contract.
- Property hooks cover named reads and writes, computed reads and writes,
  and literal-index reads executed by the matched bundle. The normal VM
  operation handles cached lookups, inheritance, accessors and exceptions.
  A read callback receives the successful result. A write callback receives the
  proposed value before the VM stores it. The hook restores a staged write's
  input register before interpreting the next instruction in that frame.
- Events carry the function ID and instruction offset. Named accesses also
  carry the HBC string ID. Computed accesses expose the key when it is a
  supported primitive. Heap values are observable as an absent
  `PrimitiveValue`. Replacement accepts primitive values. For writes,
  `replace` returns false if the original value is a heap reference or its
  register also supplies the receiver or key. Reflection and native accesses,
  property definition and deletion, and JIT execution are outside this path.
- Install before the bundle executes. The hook uses the original bundle
  bytes and requires no JavaScript-side registration or Proxy. Callbacks must
  remain on the VM thread and avoid reentering the VM. C++ callback exceptions
  discard any staged changes from that callback.
- Legacy profiles use distinct bytecode ranges for entry and property hooks.
  A shared bytecode body cannot be selected for a legacy before hook. For
  the binding-only React Native 0.76 profile, the same rule applies to return
  hooks, and literal substitution is unavailable.

### Replace a normal return

```cpp
purehermes::ReturnOptions options{};
options.all_values = true;
options.capture_arguments = true;
plan.on_return({bundle.function("loadValue").id},
    [](purehermes::ReturnContext& call) {
        if (call.result_kind() == purehermes::ValueKind::boolean)
            call.set_result(true);
        else if (call.result_kind() == purehermes::ValueKind::string ||
                 call.result_kind() == purehermes::ValueKind::object)
            call.set_result_from(0);
    }, options);
```

`result_kind()` reports the original return type. `result()` supplies a
copy of an original primitive value. Existing `on_return` registrations
invoke the callback for numeric results by default. Set `all_values` to
observe normal returns of any type. `set_result` accepts a Boolean, Number,
null or undefined. With `capture_arguments`, `set_result_from` selects an
existing JavaScript value from the active call frame. A missing argument
leaves the original return in place. `std::nullopt` selects the receiver.

The VM keeps the source value rooted until the hook copies it into the
return slot. Objects preserve their JavaScript identity, and strings retain
their full contents. The native callback uses existing VM strings and objects
from that call frame.

### Prepare new strings and objects

Use `purehermes/jsi_values.h` in the native integration that has access to the
target `facebook::jsi::Runtime`. Compile the library's small probe with the same
Hermes compiler as the target. Load it as a separate buffer alongside the
original app bundle.

```sh
hermesc -O -emit-binary -out root-probe.hbc hermes/tools/root_probe.js
```

```cpp
#include <purehermes/jsi_values.h>

namespace jsi = facebook::jsi;
auto message = std::make_shared<purehermes::PreparedValue>();
auto record = std::make_shared<purehermes::PreparedValue>();
purehermes::HookPlan plan(bundle);
plan.enable_prepared_values(purehermes::Bundle::read_file("root-probe.hbc"));
plan.before({bundle.function("skipTarget").id}, [message](purehermes::BeforeContext& call) {
    call.skip_prepared(*message);
});
purehermes::ReturnOptions options{};
options.all_values = true;
plan.on_return({bundle.function("returnTarget").id}, [record](purehermes::ReturnContext& call) {
    call.set_prepared_result(*record);
}, options);

// Run after successful installation and before calling the target functions.
purehermes::PreparedValues values(jsiRuntime, plan);
*message = values.string("準備済み");
jsi::Object object(jsiRuntime);
object.setProperty(jsiRuntime, "ready", true);
*record = values.object(std::move(object));
```

Prepare the values on the VM thread outside hook callbacks. Keep the
`PreparedValues` owner alive for as long as the callbacks need those values and
destroy it on the same thread before destroying the Runtime. The probe verifies
the stock VM's JSI root slot. At return time the hook reads the current rooted
value, so a GC between preparation and the callback is safe. Reusing a prepared
object returns the same JavaScript object. A token from another Runtime or an
expired token leaves the original call or return in place.

To build the stock Android harness, configure `hermes/tests/android` with the
same Android ARM64 toolchain as the device suite. Set
`PUREHERMES_TEST_STOCK_DISPATCH=ON`, `REPOSITORY`, `VM_LIBRARY` and
`HERMES_JSI_LIBRARY` to the matching stock VM and JSI binaries, and
`HERMES_SOURCE` and `HERMES_JSI_INCLUDE` to their header roots. Set
`PUREHERMES_STOCK_PROFILE_DIR` to the directory containing the generated
`profile.h` so the harness exercises the explicit profile route. Compile
`hermes/tests/stock_fixture.js` with the matching `hermesc -O -emit-binary` and
place the separately compiled `root-probe.hbc` beside it. Pass the fixture
HBC to the existing JNI harness with `libtest.so`, fbjni and its
Java classes. The fixture runs through ordinary JavaScript and JSI on the
stock VM and compares the loaded HBC bytes with the original buffer.

The generated-profile harness passed under Android ART in QEMU ARM64 with
4 KiB pages on React Native 0.76.0 and the pinned unmodified build for HBC 96,
the pinned unmodified build for HBC 97, Maven release `250829098.0.19` for HBC
98, and Maven releases `260318099.0.5` and `260318099.0.9` for HBC 99. Each
profile was generated from the stripped ELF in its fixture APK.

## JavaScript hooks on a stock VM

Use `hermes/js/proxy_hooks.js` on a function-valued own data property that your
application controls. The module exports `hookMethod(owner, key, observe)`.
An embedder can also evaluate the file with JSI `evaluateJavaScript` and use
the returned function as the installer.

```js
const hookMethod = require('./hermes/js/proxy_hooks');
const dispose = hookMethod(service, 'update', (event) => {
  if (event.type === 'return') console.log(event.value);
});
// Calls through service.update now run the observer.
dispose();
```

- An ordinary call emits `call` and then `return` with the value or `throw`
  with the original exception. Both events share `event.call`, which contains
  the original `receiver` and a shallow copy of `args`. Observer exceptions
  propagate to the caller. A returned `Promise` is the immediate return value.
- The key is a string or symbol. The property must be writable or configurable.
  For a prototype method, pass the prototype that owns the property.
  Constructors and direct calls via references captured before installation
  emit no events. Future property lookups use the proxy, including JS-to-JS
  calls that go through that property.
- `dispose()` stops observations, including from saved references to that proxy.
  It returns `true` when it restores the previous value. A property replaced,
  deleted, or made immutable by the application is left alone. If multiple
  hooks wrap the same property, dispose them in reverse installation order
  to restore the original function. A call already in progress still reports
  its terminal event to the observer that saw its entry.

The same module exports `wrapCall` and `watchProperties` for application code
that can pass wrapped functions and objects to its callers. Both use standard
JavaScript proxies and run without a native `RuntimeProfile`.

```js
const { wrapCall, watchProperties } = require('./hermes/js/proxy_hooks');
const update = wrapCall(service.update, ({ args, skip }) => {
  if (args[0] < 0) skip(undefined);
  else args[0] *= 2;
});
update.call(service, 3);

const view = watchProperties(state, {
  read(access) {
    if (access.key === 'count') access.replace(access.value + 1);
  },
  write(access) {
    if (access.key === 'count') access.replace(Math.max(0, access.value));
  },
});
```

- `wrapCall` runs `before` synchronously for ordinary calls. Changes to `args`
  are passed to the function with the original `this`. Calling `skip(value)`
  returns that value without running the body. Construction goes through to
  the target's constructor. Callback exceptions propagate to the caller.
- `watchProperties` observes reads through the returned proxy after
  `Reflect.get` and writes before `Reflect.set`. The callbacks receive the key,
  receiver and value. `replace` affects that access, including replacements
  with `undefined`. Symbols, array indices, and inherited accessors use normal
  proxy and receiver semantics. Frozen properties retain proxy invariants.
  Direct references to the original object and operations such as
  `Object.defineProperty` are outside the two traps. Methods or accessors
  requiring an unproxied receiver, such as private fields or some built-ins,
  may reject a proxy receiver.

To test against a stock VM, include `hermes/tests/proxy_device.cmake` in an
Android CMake project and set `HERMES_VM` and `HERMES_SOURCE` to the library
and matching Hermes source tree. For a VM with a separate JSI library, set
`HERMES_JSI_LIBRARY` and `HERMES_JSI_INCLUDE` to the matching library and
header root. Compile `hermes/tests/proxy_fixture.js` with the matching
`hermesc -O -emit-binary` and place `proxy_hooks.js` and `proxy_test.js` beside
the resulting HBC. Run `purehermes_proxy_device` with the HBC path and the VM
libraries on `LD_LIBRARY_PATH`. For the existing Android JNI test harness,
set `PUREHERMES_PROXY_TEST_JNI=ON` to produce `libtest.so`.

The suite passed on Android 15 ARM64 QEMU using the React Native 0.76.0 release
VM for HBC 96 with 4 KiB pages and an unmodified build of the pinned HBC 97 VM
with 16 KiB pages. It checked calls through the replaced property, calls through
a reference captured earlier, exception propagation, recursion, and cleanup
after the application replaces or freezes the property. The HBC buffer was
compared with its original bytes after the run.

## Before, skip and own properties in an embedded Hermes VM

Build the source adapter for the pinned HBC 96–99 interpreters with JIT
disabled. The build writes to a separate `android-interpreter-hooks` directory
for each version. It produces `API/hermes/libhermes.so` for HBC 96 and
`lib/libhermesvm.so` for HBC 97–99.

```sh
uv run --locked --group build python hermes/tools/build_toolchains.py \
  --versions 96 97 98 99 --interpreter-hooks --link-page-size 16384
```

Link the adapted VM and `purehermes::core` into the app. Register a
`purehermes::InterpreterHook` in a lexical scope on the thread running JS.
The `Bundle` and optional user data must outlive the registration.

```cpp
#include <purehermes/interpreter_hooks.h>

auto bundle = purehermes::Bundle::read_file("app.hbc");
auto id = bundle.function("update").id;
purehermes::InterpreterHook hook(
    bundle, {id},
    [](purehermes::CallContext& call, void*) noexcept {
        if (call.argument_count() == 0) {
            call.skip(0.0);
            return;
        }
        call.set_argument(0, 5.0);
        call.set_own_property(std::nullopt, u"enabled", true);
    },
    [](purehermes::CallContext& call, void*) noexcept {
        const auto value = call.result();
        if (value && std::holds_alternative<double>(*value)) {
            call.set_result(std::get<double>(*value) + 1);
        }
    });
// Invoke the selected function through the app's Hermes runtime in this scope.
```

- The adapter matches the entire bytecode buffer and function ID. An
  innermost matching registration determines both callbacks. A registration
  covers every runtime executing that HBC on the registering thread.
- Ordinary interpreted calls from JSI or JavaScript run the before callback
  before parameters are read. It can inspect the actual argument count and
  copy Number, bool, null and undefined arguments and receiver. Replacements
  address existing explicit argument slots. The interpreter gives the adapter
  the function ID and frame it already uses to execute the call.
- Skip returns the supplied primitive immediately. The after callback runs
  on a normal bytecode return and can replace it with a primitive. A skipped
  or thrown call has no after callback. Constructors and generator/async
  function bodies are outside this API. Inlined calls have no callee frame.
- Own-property access works on ordinary object receivers and arguments.
  It reads primitives from existing data slots. `set_own_property_from`
  copies a value from `this` or an argument into an existing writable slot,
  including heap references. The VM's slot setter applies the write barrier.
- The before callback updates existing slots without VM allocation.
  The HBC 96 build with compressed slots accepts inline integers for Number
  property stores at entry. Use the after callback for values that need boxing.
  The after callback can also store boxed numbers and use
  `define_own_property` or `define_own_property_from` to create an own data
  property on an extensible ordinary object. The VM roots the receiver,
  property name, and source value during allocation. Existing properties
  retain their attributes. Accessors, prototype traversal, proxies,
  host objects, and array indexes are outside this API.
- Property changes on callback objects are explicit. A successful allocation
  may move VM objects, and the adapter rereads the rooted return register
  after the callback. VM exceptions from property creation reach the caller.
  Do not invoke JS or use the callback context on another thread. The
  callback context expires at the end of the callback.
- This adapter is a separate integration from the release `HookPlan`. The
  `after` callback is its normal-return API. Use the profile-based
  `on_return` API with supported stock VM binaries.

The native Android regression program is
`hermes/tests/interpreter_device.cpp`. An Android CMake consumer can include
`hermes/tests/interpreter_device.cmake` after adding this repository as a
subdirectory, with `HERMES_VM` set to the adapted ELF and `HERMES_SOURCE`
pointing to the pinned source. Compile `hermes/tests/interpreter_fixture.js`
with the pinned `hermesc -O -emit-binary`. For HBC 96–98, set
`PUREHERMES_INTERPRETER_TEST_EXECUTABLE=ON` and run
`purehermes_interpreter_device` on Android with the HBC fixture path and the
adapted VM on `LD_LIBRARY_PATH`. For HBC 99, load the default `libtest.so`
through the Android suite's `MainActivity` with the adapted VM, fbjni and the
fixture. On a headless ART guest, use the Java command-line entry point with
the fixture path. The suite reports the page size and checks the hook behavior.

The adapted HBC 96–99 suites passed in headless ARM64 QEMU guests with
Android 15 and a 16 KiB kernel. The suite checked separate JSI and JS-to-JS
call events, skip and normal return, shared bytecode offsets, recursion,
exceptions, constructors, generators, and own-property reads, writes and
additions across two runtimes. Collections before and after the writes checked
that copied object references remained reachable. The suite also compared the
HBC buffer with its original contents after execution.
The stock HBC 98 and 99 release-profile suites also passed on that 16 KiB
guest with 40 matched return callbacks each.

## Reproduce the Android suite

Prerequisites: uv, Java, Clang, Ninja, Android SDK platform 35 and build tools
37.0.0, and NDK 27.1.12297006. Python 3.13 is selected by `.python-version`;
`pyproject.toml` and `uv.lock` declare all Python dependencies. The `build` group
provides CMake 3.31.10 because older Hermes does not support CMake 4 policies.
The optional `injection` group pins Frida 17.2.17 and its compatible CLI.

```sh
uv sync --locked
uv run --locked --group build python hermes/tools/build_toolchains.py
uv run --locked --group build python hermes/tools/device_suite.py
uv run --locked python hermes/tools/run_device.py
uv run --locked python hermes/tools/run_device.py \
  --serial "$DEVICE_SERIAL" --reports /path/to/reports/16k
```

Use `build_toolchains.py --fetch-only` to fetch sources without compiling.
The full commit is part of the cache path, so changing a pin selects a fresh
source and build directory. The prior version-only cache is not reused.

The first step downloads pinned official sources and fbjni test dependencies;
all builds stay under `build/`. The Android harness and fbjni CMake configuration
are checked-in files; their paths are supplied through CMake variables. Hermes
source is left unchanged. Each APK uses one real VM and its matching compiler,
an unchanged HBC asset, Release native
harness code and a build-specific profile. `device_suite.py` creates a local
throwaway test signing key. Rebuilding can change Build IDs; the harness tests
its freshly extracted explicit profile without automatically promoting it.
VMs and harnesses link with 16KB ELF alignment by default. For historical 4KB
VM builds, pass `--link-page-size 4096` to `build_toolchains.py`; this changes
the VM's Build ID and requires rebuilding the harness with its new profile.

`run_device.py` uses local ADB by default, installing the test package
`org.purehermes.test` on the selected ARM64 Android device. Choose a device with
`--serial` or `ANDROID_SERIAL`; otherwise ADB performs its normal selection.
`--adb PATH` selects a local ADB executable; otherwise SDK discovery or PATH
is used.
The runner requires PASS for every requested version and saves per-process logs
and a matrix under `build/hermes-reports/`. Use `--reports PATH` to choose a
directory outside this checkout. Select a separately booted 16KB ARM64 AVD for
the second run.
Both the device and the harness log their actual page size. The same 16KB-aligned
builds passed on 4KB and 16KB kernels. Android's compatibility loading of older
4KB-aligned VMs is not guaranteed; the failed initial attempts are retained.

Host tests include 40,008-byte functions that force overflow headers, shared
bytecode bodies, UTF-16 surrogate strings, array/object literal references,
malformed inputs, mixed consumer builds and ARM64 CFI/BTI/FP register preservation.
The intentionally unrolled `tests/fixtures/large.js` is also checked in.
Regenerate goldens explicitly with
`uv run --locked python hermes/tools/generate_fixtures.py --output ...`;
ordinary tests never regenerate tracked fixtures.

The [hookme app and injection demo](example/README.md) live in `example/app/`
and `example/demo/`. Metadata is generated for each release APK and accepted
only when the full original bundle bytes match. Machine-local verification
records are kept separately from the repository; choose their location with
the runner's `--reports` option.
