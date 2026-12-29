# hookme for Hermes

- [app/](app/README.md): the Expo / React Native counter app, named `hookme`.
- [demo/](demo/README.md): build and inject the native `purehermes::core` payload.

The normal release APK increments by one. The separately loaded native payload
changes the selected updater's numeric return to add ten and maps its button
literal to `+10`. The source and APK are not patched to obtain that behavior.

The app also shows two instances of the same React Native component. Each
update adds 10 to the instrumented instance's direct `useState` update,
functional `useState` update, and `useReducer` state. Its fourth Hook and all
four values in the comparison instance increase by 1. The reset button
remounts both instances. This part of the demo uses the stock Hermes
[JavaScript proxy API](../README.md#javascript-hooks-on-a-stock-vm) directly.

The Android package is `com.example.hermes.hookme`, so it can coexist with the
[Dart example](../../dart/example/README.md), `com.example.hookme`.
The original external pwnme project and its historical verification artifacts
remain outside this checkout.
