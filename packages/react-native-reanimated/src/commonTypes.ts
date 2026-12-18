/**
 * Shared types and enums for the JS layer.
 *
 * Mirrors the pinned public declarations without importing them: the published
 * interface is checked against this file by `check-surface`.
 */

/** How an animation reacts to the "reduce motion" accessibility setting. */
export enum ReduceMotion {
  /** Follow the system setting. */
  System = 'system',
  /** Always skip the animation. */
  Always = 'always',
  /** Always play the animation. */
  Never = 'never',
}

export enum LayoutAnimationType {
  ENTERING = 1,
  EXITING = 2,
  LAYOUT = 3,
  /** Keyed by view tag. */
  SHARED_ELEMENT_TRANSITION = 4,
  /** Keyed by placeholder nativeID until the view mounts. */
  SHARED_ELEMENT_TRANSITION_NATIVE_ID = 5,
  /** Keyed by view tag. */
  SHARED_ELEMENT_TRANSITION_PROGRESS = 6,
  /** Keyed by placeholder nativeID until the view mounts. */
  SHARED_ELEMENT_TRANSITION_PROGRESS_NATIVE_ID = 7,
}

export enum SensorType {
  ACCELEROMETER = 1,
  GYROSCOPE = 2,
  GRAVITY = 3,
  MAGNETIC_FIELD = 4,
  ROTATION = 5,
}

export enum IOSReferenceFrame {
  XArbitraryZVertical = 0,
  XArbitraryCorrectedZVertical = 1,
  XMagneticNorthZVertical = 2,
  XTrueNorthZVertical = 3,
  Auto = 4,
}

export enum InterfaceOrientation {
  ROTATION_0 = 0,
  ROTATION_90 = 90,
  ROTATION_180 = 180,
  ROTATION_270 = 270,
}

export enum KeyboardState {
  UNKNOWN = 0,
  OPENING = 1,
  OPEN = 2,
  CLOSING = 3,
  CLOSED = 4,
}

export type Timestamp = number;

export type StyleProps = Record<string, unknown>;

export type Animatable = number | string | number[];
export type AnimatableObject = { [key: string]: Animatable };
export type AnimatableValue = Animatable | AnimatableObject;

export type EasingFunction = (t: number) => number;

export interface EasingFunctionFactory {
  factory: () => EasingFunction;
  bezier?: [number, number, number, number];
}

/** A function called when an animation completes or is cancelled. */
export type AnimationCallback = (finished?: boolean, current?: AnimatableValue) => void;

export interface AnimationObject<T = AnimatableValue> {
  [key: string]: any;
  callback?: AnimationCallback;
  current?: T;
  toValue?: AnimationObject<T>['current'];
  startValue?: AnimationObject<T>['current'];
  finished?: boolean;
  cancelled?: boolean;
  reduceMotion?: boolean;
  onFrame: (animation: any, timestamp: Timestamp) => boolean;
  onStart: (
    nextAnimation: any,
    current: any,
    timestamp: Timestamp,
    previousAnimation: any
  ) => void;
}

export interface Animation<T extends AnimationObject> extends AnimationObject {
  onFrame: (animation: T, timestamp: Timestamp) => boolean;
  onStart: (
    nextAnimation: T,
    current: AnimatableValue,
    timestamp: Timestamp,
    previousAnimation: Animation<any> | null | T
  ) => void;
}

export interface HigherOrderAnimation {
  isHigherOrder?: boolean;
}

export interface SharedValue<Value = unknown> {
  value: Value;
  get(): Value;
  set(value: Value | ((value: Value) => Value)): void;
  addListener(listenerID: number, listener: (value: Value) => void): void;
  removeListener(listenerID: number): void;
  modify(modifier?: (value: Value) => Value, forceUpdate?: boolean): void;
}

export interface Mutable<Value = unknown> extends SharedValue<Value> {
  _isReanimatedSharedValue: true;
  _animation?: AnimationObject<Value> | null;
  _value: Value;
  setDirtyFlag: (dirty: boolean) => void;
}

export interface Descriptor {
  tag: number | object;
  shadowNodeWrapper: unknown;
}

export interface ViewDescriptorsSet {
  value: readonly Descriptor[];
  add: (descriptor: Descriptor) => void;
  remove: (descriptor: Descriptor) => void;
}

export type MapperRawInputs = unknown[];
export type MapperOutputs = SharedValue[];

export type AnimationFunction = (a?: any, b?: any, c?: any) => any;

export type AnimatedPropsAdapterFunction = (props: Record<string, unknown>) => void;

export interface StyleLayoutAnimation extends HigherOrderAnimation {
  current: StyleProps;
  styleAnimations: unknown;
  onFrame: (animation: StyleLayoutAnimation, timestamp: Timestamp) => boolean;
  onStart: (
    nextAnimation: StyleLayoutAnimation,
    current: unknown,
    timestamp: Timestamp,
    previousAnimation: StyleLayoutAnimation
  ) => void;
  callback?: AnimationCallback;
}

export interface LayoutAnimation {
  initialValues: StyleProps;
  animations: StyleProps;
  callback?: (finished: boolean) => void;
}

type LayoutAnimationOptions =
  | 'originX'
  | 'originY'
  | 'width'
  | 'height'
  | 'borderRadius'
  | 'globalOriginX'
  | 'globalOriginY';

type CurrentLayoutAnimationValues = {
  [K in LayoutAnimationOptions as `current${Capitalize<string & K>}`]: number;
};
type TargetLayoutAnimationValues = {
  [K in LayoutAnimationOptions as `target${Capitalize<string & K>}`]: number;
};

interface WindowDimensions {
  windowWidth: number;
  windowHeight: number;
}

export type EntryAnimationsValues = TargetLayoutAnimationValues & WindowDimensions;
export type ExitAnimationsValues = CurrentLayoutAnimationValues & WindowDimensions;
export type LayoutAnimationValues = CurrentLayoutAnimationValues &
  TargetLayoutAnimationValues &
  WindowDimensions;

export type EntryExitAnimationFunction =
  | ((targetValues: EntryAnimationsValues) => LayoutAnimation)
  | ((targetValues: ExitAnimationsValues) => LayoutAnimation)
  | (() => LayoutAnimation);

export type LayoutAnimationFunction = (targetValues: LayoutAnimationValues) => LayoutAnimation;
export type AnimationConfigFunction<T> = (targetValues: T) => LayoutAnimation;

export interface ILayoutAnimationBuilder {
  build: () => LayoutAnimationFunction;
}

export interface IEntryExitAnimationBuilder {
  build: () => EntryExitAnimationFunction;
}

export interface BaseLayoutAnimationConfig {
  duration?: number;
  easing?: EasingFunction | EasingFunctionFactory;
  type?: AnimationFunction;
  damping?: number;
  dampingRatio?: number;
  mass?: number;
  stiffness?: number;
  overshootClamping?: boolean;
  energyThreshold?: number;
}

export interface BaseBuilderAnimationConfig extends BaseLayoutAnimationConfig {
  rotate?: number | string;
}

export type LayoutAnimationAndConfig = [AnimationFunction, BaseBuilderAnimationConfig];

export interface KeyframeProps extends StyleProps {
  easing?: EasingFunction | EasingFunctionFactory;
}

export type ValidKeyframeProps = KeyframeProps &
  Record<number, KeyframeProps> & {
    from?: KeyframeProps;
    to?: KeyframeProps;
  };

export type MaybeInvalidKeyframeProps = Record<number, KeyframeProps> & {
  to?: KeyframeProps;
  from?: KeyframeProps;
};

export interface LayoutAnimationBatchItem {
  viewTag: number;
  type: LayoutAnimationType;
  config: unknown;
  sharedTransitionTag?: string;
  sharedTransitionCallback?: unknown;
  sharedTransitionContentFade?: {
    fadeIn: unknown;
    fadeOutEnd: number;
  };
  sharedTransitionFollowsTarget?: boolean;
}

export interface SensorConfig {
  interval: number | 'auto';
  adjustToInterfaceOrientation: boolean;
  iosReferenceFrame: IOSReferenceFrame;
}

export type Value3D = {
  x: number;
  y: number;
  z: number;
  interfaceOrientation: InterfaceOrientation;
};

export type ValueRotation = {
  qw: number;
  qx: number;
  qy: number;
  qz: number;
  yaw: number;
  pitch: number;
  roll: number;
  interfaceOrientation: InterfaceOrientation;
};

export type SensorValueMap = {
  [SensorType.ACCELEROMETER]: Value3D;
  [SensorType.GYROSCOPE]: Value3D;
  [SensorType.GRAVITY]: Value3D;
  [SensorType.MAGNETIC_FIELD]: Value3D;
  [SensorType.ROTATION]: ValueRotation;
};

export type SensorValue = SensorValueMap[SensorType];

export type AnimatedSensor<T extends SensorValue> = {
  sensor: SharedValue<T>;
  unregister: () => void;
  isAvailable: boolean;
  config: SensorConfig;
};

export interface AnimatedKeyboardOptions {
  isStatusBarTranslucentAndroid?: boolean;
  isNavigationBarTranslucentAndroid?: boolean;
}

export type AnimatedKeyboardInfo = {
  height: SharedValue<number>;
  state: SharedValue<KeyboardState>;
};

export interface MeasuredDimensions {
  x: number;
  y: number;
  width: number;
  height: number;
  pageX: number;
  pageY: number;
}

export type ShadowNodeWrapper = {
  __nativeStateShadowNodeWrapper: never;
};
