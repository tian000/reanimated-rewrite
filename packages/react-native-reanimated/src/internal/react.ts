/**
 * Structural views of the `react` and `react-native` peer modules.
 *
 * We only describe the surface this package touches. Keeping the description
 * local means the façade has no compile-time dependency on the peer packages
 * (they are `peerDependencies`, resolved by the host application), while still
 * giving the implementation typed hooks, elements and host components.
 */
import { requireOrThrow, tryRequire } from './runtime';

export type DependencyList = readonly unknown[] | undefined;
export type MutableRefObject<T> = { current: T };
export type SetState<T> = (value: T | ((previous: T) => T)) => void;
export type EffectCallback = () => void | (() => void);
export type ReactElement = unknown;

export interface ContextLike<T> {
  Provider: unknown;
  Consumer: unknown;
  readonly _currentValue?: T;
}

export interface ReactNamespace {
  version?: string;
  useRef<T>(initial: T): MutableRefObject<T>;
  useState<T>(initial: T | (() => T)): [T, SetState<T>];
  useEffect(effect: EffectCallback, dependencies?: DependencyList): void;
  useLayoutEffect(effect: EffectCallback, dependencies?: DependencyList): void;
  useInsertionEffect(effect: EffectCallback, dependencies?: DependencyList): void;
  useMemo<T>(factory: () => T, dependencies?: DependencyList): T;
  useCallback<T extends (...args: never[]) => unknown>(callback: T, dependencies?: DependencyList): T;
  useReducer<S, A>(reducer: (state: S, action: A) => S, initial: S): [S, (action: A) => void];
  useContext<T>(context: ContextLike<T>): T;
  useSyncExternalStore?<T>(
    subscribe: (onStoreChange: () => void) => () => void,
    getSnapshot: () => T
  ): T;
  createContext<T>(defaultValue: T): ContextLike<T>;
  createElement(type: unknown, props?: unknown, ...children: unknown[]): ReactElement;
  cloneElement(element: unknown, props?: unknown): ReactElement;
  isValidElement(value: unknown): boolean;
  Children: { toArray(children: unknown): unknown[]; only(children: unknown): ReactElement };
  Fragment: unknown;
  StrictMode: unknown;
  Component: new (props: unknown) => unknown;
  PureComponent: new (props: unknown) => unknown;
  memo(component: unknown): unknown;
  forwardRef(render: (props: unknown, ref: unknown) => ReactElement): unknown;
  startTransition?(callback: () => void): void;
}

export interface NativeScrollEvent {
  nativeEvent: {
    contentOffset: { x: number; y: number };
    contentSize: { width: number; height: number };
    layoutMeasurement: { width: number; height: number };
    velocity?: { x: number; y: number };
    zoomScale?: number;
    target?: number;
  };
  timeStamp: number;
}

export type HostComponent = unknown;

export interface ReactNativeNamespace {
  Platform: { OS: string; select<T>(specifics: Record<string, T>): T };
  StyleSheet: {
    create<T extends Record<string, unknown>>(styles: T): T;
    flatten(style: unknown): Record<string, unknown>;
    compose(a: unknown, b: unknown): unknown;
    hairlineWidth: number;
    absoluteFill: unknown;
    absoluteFillObject: Record<string, unknown>;
  };
  View: HostComponent;
  Text: HostComponent;
  Image: HostComponent;
  ScrollView: HostComponent;
  TextInput: HostComponent;
  Pressable: HostComponent;
  FlatList: HostComponent;
  SectionList: HostComponent;
  Animated: { View: HostComponent; Text: HostComponent; ScrollView: HostComponent };
  findNodeHandle(instance: unknown): number | null;
  UIManager?: Record<string, unknown>;
  NativeModules?: Record<string, unknown>;
  DeviceEventEmitter?: {
    addListener(event: string, listener: (payload: unknown) => void): { remove(): void };
  };
  Dimensions: {
    get(dimension: string): { width: number; height: number; scale: number; fontScale: number };
    addEventListener(type: string, handler: () => void): { remove(): void };
  };
  Keyboard?: {
    addListener(event: string, listener: (payload: unknown) => void): { remove(): void };
    dismiss(): void;
  };
  processColor?: (color: unknown) => number | null;
  DynamicColorIOS?: (value: { light: string; dark: string }) => unknown;
  PlatformColor?: (...names: string[]) => unknown;
  I18nManager?: { isRTL: boolean };
  PixelRatio?: { get(): number };
}

let reactCache: ReactNamespace | null | undefined;
let reactNativeCache: ReactNativeNamespace | null | undefined;

/** Returns the `react` namespace, throwing when the host has not provided it. */
export function getReact(): ReactNamespace {
  if (reactCache === undefined) {
    reactCache = tryRequire<ReactNamespace>('react');
  }
  return reactCache ?? requireOrThrow<ReactNamespace>('react');
}

/** Returns the `react-native` namespace, throwing when unavailable. */
export function getReactNative(): ReactNativeNamespace {
  if (reactNativeCache === undefined) {
    reactNativeCache = tryRequire<ReactNativeNamespace>('react-native');
  }
  return reactNativeCache ?? requireOrThrow<ReactNativeNamespace>('react-native');
}

/** A host instance as reached through a React ref. */
export interface HostInstanceLike {
  _nativeTag?: number;
  nativeTag?: number;
  __nativeTag?: number;
  node?: unknown;
  getScrollableNode?: () => HostInstanceLike | null;
  getNativeScrollRef?: () => HostInstanceLike | null;
  getScrollResponder?: () => HostInstanceLike | null;
  getNode?: () => HostInstanceLike;
  setNativeProps?: (props: Record<string, unknown>) => void;
  measure?: (
    callback: (x: number, y: number, width: number, height: number, pageX: number, pageY: number) => void
  ) => void;
  measureInWindow?: (callback: (x: number, y: number, width: number, height: number) => void) => void;
  scrollTo?: (options: { x?: number; y?: number; animated?: boolean } | number, y?: number, animated?: boolean) => void;
  dispatchCommand?: (commandName: string, args: unknown[]) => void;
  __internalInstanceHandle?: unknown;
}

/**
 * Reads a native view tag from a host instance. Fabric exposes the tag on
 * `__nativeTag`; the legacy renderer used `_nativeTag`/`nativeTag`.
 */
export function viewTagOf(instance: unknown): number | null {
  if (typeof instance === 'number' && Number.isFinite(instance)) {
    return instance;
  }
  if (instance === null || typeof instance !== 'object') {
    return null;
  }
  const candidate = instance as HostInstanceLike;
  const tag = candidate.__nativeTag ?? candidate._nativeTag ?? candidate.nativeTag;
  return typeof tag === 'number' && Number.isFinite(tag) ? tag : null;
}
