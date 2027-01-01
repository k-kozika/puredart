import { useReducer, useState } from "react";
import { Text, View, StyleSheet, Button } from "react-native";
import { watchProperties, wrapCall } from "../../../../js/proxy_hooks";
import { counterStep, setDirectCounter } from "../counter";

const hookedDirect = wrapCall(setDirectCounter, ({ args }) => { args[1] += 9; });
// Keep this updater separate from the legacy demo's native hook selector.
function hookCounterStep(value: number) {
  return value + 1;
}

const hookedStep = wrapCall(hookCounterStep, ({ args }) => { args[0] += 9; });

function reduceCounter(state: { count: number }, action: { increment: number }) {
  return { count: state.count + action.increment };
}

function HookCounters({ instrumented }: { instrumented: boolean }) {
  const [direct, setDirect] = useState(0);
  const [functional, setFunctional] = useState(0);
  const [control, setControl] = useState(0);
  const [reduced, dispatch] = useReducer(reduceCounter, { count: 0 });
  const label = instrumented ? "対象" : "比較";

  return (
    <View>
      <Text testID={instrumented ? "instrumented-values" : "control-values"}>
        {label}　直接 {direct}　関数 {functional}　Reducer {reduced.count}　別 Hook {control}
      </Text>
      <Button title={`${label}を更新`} onPress={() => {
        const updateDirect = instrumented ? hookedDirect : setDirectCounter;
        updateDirect(setDirect, direct + 1);
        setFunctional(instrumented ? hookedStep : hookCounterStep);
        const action = { increment: 1 };
        dispatch(instrumented ? watchProperties(action, {
          read(access) {
            if (access.key === "increment") access.replace(10);
          },
        }) : action);
        setControl(hookCounterStep);
      }} />
    </View>
  );
}

export default function Index() {
  const [counter, setCounter] = useState(0);
  const [generation, setGeneration] = useState(0);

  const handleCount = () => {
    setCounter(counterStep);
  };

  return (
    <View style={styles.container}>
      <Text>Counter App</Text>
      <Text>You have pushed the button this many times: {counter}</Text>
      <Button onPress={handleCount} title="+1"></Button>
      <HookCounters key={`instrumented-${generation}`} instrumented />
      <HookCounters key={`control-${generation}`} instrumented={false} />
      <Button title="Hook の検証をリセット" onPress={() => setGeneration(value => value + 1)} />
    </View>
  );
}

const styles = StyleSheet.create({
  container: {
    flex: 1,
    alignItems: "center",
    justifyContent: "center",
  },
});
