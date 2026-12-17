export function notImplemented(name: string): any {
  return () => {
    throw new Error(`[react-native-worklets] ${name} is not implemented yet`);
  };
}

export function notImplementedObject(name: string): any {
  return new Proxy(
    {},
    {
      get(_target, prop) {
        return () => {
          throw new Error(`[react-native-worklets] ${name}.${String(prop)} is not implemented yet`);
        };
      },
    }
  );
}
