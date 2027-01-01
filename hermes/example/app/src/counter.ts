// Pass the updater as a function so the release HBC retains a selectable body.
export function counterStep(value: number): number {
  return value + 1;
}

export function setDirectCounter(set: (value: number) => void, value: number): void {
  set(value);
}
