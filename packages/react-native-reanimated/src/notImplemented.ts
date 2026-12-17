export function notImplemented(name: string): any {
  return () => {
    throw new Error(`[react-native-reanimated] ${name} is not implemented yet`);
  };
}
