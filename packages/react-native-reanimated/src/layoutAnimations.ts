/**
 * Layout animations, entering/exiting presets and CSS-style keyframes.
 *
 * A builder is a small immutable-ish configuration object; `build()` turns it
 * into the `<values> -> { initialValues, animations }` function that the native
 * side (or the JS runtime) evaluates when a view is laid out.
 */
import type {
  AnimationCallback,
  AnimationFunction,
  BaseBuilderAnimationConfig,
  EntryAnimationsValues,
  EntryExitAnimationFunction,
  EasingFunction,
  EasingFunctionFactory,
  ILayoutAnimationBuilder,
  LayoutAnimation,
  LayoutAnimationAndConfig,
  LayoutAnimationBatchItem,
  LayoutAnimationFunction,
  LayoutAnimationValues,
  StyleProps,
  ValidKeyframeProps,
} from './commonTypes';
import { LayoutAnimationType, ReduceMotion } from './commonTypes';
import { withDelay, withRepeat, withSequence, withSpring, withTiming } from './animations';
import { Easing } from './easing';
import { getReduceMotionForAnimation } from './reducedMotion';
import { logger } from './logger';
import { tryRequire } from './internal/runtime';

const DEFAULT_LAYOUT_DURATION = 300;

/** Adapter for the public `(finished: boolean) => void` callback signature. */
function asCallback(
  callback?: (finished: boolean) => void
): AnimationCallback | undefined {
  return callback as unknown as AnimationCallback | undefined;
}
const DEFAULT_DELAY = 0;
const PERCENT_BASE = 100;

/** Runs `animation` through the configured delay. */
export type DelayFunction = (animation: unknown) => unknown;

export class BaseAnimationBuilder {
  durationV?: number;

  delayV?: number;

  reduceMotionV: ReduceMotion = ReduceMotion.System;

  randomizeDelay = false;

  callbackV?: (finished: boolean) => void;

  static createInstance<T extends typeof BaseAnimationBuilder>(this: T): InstanceType<T> {
    return new this() as InstanceType<T>;
  }

  static duration<T extends typeof BaseAnimationBuilder>(
    this: T,
    durationMs: number
  ): InstanceType<T> {
    return this.createInstance().duration(durationMs);
  }

  duration(durationMs: number): this {
    this.durationV = durationMs;
    return this;
  }

  static delay<T extends typeof BaseAnimationBuilder>(this: T, delayMs: number): InstanceType<T> {
    return this.createInstance().delay(delayMs);
  }

  delay(delayMs: number): this {
    this.delayV = delayMs;
    return this;
  }

  static withCallback<T extends typeof BaseAnimationBuilder>(
    this: T,
    callback: (finished: boolean) => void
  ): InstanceType<T> {
    return this.createInstance().withCallback(callback);
  }

  withCallback(callback: (finished: boolean) => void): this {
    this.callbackV = callback;
    return this;
  }

  static reduceMotion<T extends typeof BaseAnimationBuilder>(
    this: T,
    reduceMotion: ReduceMotion
  ): InstanceType<T> {
    return this.createInstance().reduceMotion(reduceMotion);
  }

  reduceMotion(reduceMotionV: ReduceMotion): this {
    this.reduceMotionV = reduceMotionV;
    return this;
  }

  static randomDelay<T extends typeof BaseAnimationBuilder>(this: T): InstanceType<T> {
    return this.createInstance().randomDelay();
  }

  randomDelay(): this {
    this.randomizeDelay = true;
    return this;
  }

  static getDuration(): number {
    return DEFAULT_LAYOUT_DURATION;
  }

  getDuration(): number {
    return this.durationV ?? DEFAULT_LAYOUT_DURATION;
  }

  getDelay(): number {
    if (!this.randomizeDelay) {
      return this.delayV ?? DEFAULT_DELAY;
    }
    return Math.random() * PERCENT_BASE;
  }

  getReduceMotion(): ReduceMotion {
    return this.reduceMotionV;
  }

  getDelayFunction(): DelayFunction {
    const delay = this.getDelay();
    const reduceMotion = getReduceMotionForAnimation(this.reduceMotionV);
    return (animation: unknown): unknown => {
      if (reduceMotion === true) {
        return animation;
      }
      return delay > 0 ? withDelay(delay, animation as never, this.reduceMotionV) : animation;
    };
  }

  static build<T extends typeof BaseAnimationBuilder>(
    this: T
  ): EntryExitAnimationFunction | LayoutAnimationFunction {
    return this.createInstance().build();
  }

  build(): EntryExitAnimationFunction | LayoutAnimationFunction {
    const duration = this.getDuration();
    const delayFunction = this.getDelayFunction();
    const callback = this.callbackV;
    const reduceMotion = getReduceMotionForAnimation(this.reduceMotionV);
    return (values: LayoutAnimationValues): LayoutAnimation => ({
      initialValues: {},
      animations: {
        opacity: delayFunction(
          withTiming(1, { duration, reduceMotion: this.reduceMotionV, easing: Easing.linear }, asCallback(callback))
        ),
      },
      callback,
    });
  }
}

export class AnimationConfigBuilder extends BaseAnimationBuilder {
  easingV?: EasingFunction | EasingFunctionFactory;

  rotateV?: string;

  type?: AnimationFunction;

  dampingV?: number;

  dampingRatioV?: number;

  massV?: number;

  stiffnessV?: number;

  overshootClampingV?: boolean;

  energyThresholdV?: number;

  static easing<T extends typeof AnimationConfigBuilder>(
    this: T,
    easingFunction: EasingFunction | EasingFunctionFactory
  ): InstanceType<T> {
    return this.createInstance().easing(easingFunction) as InstanceType<T>;
  }

  easing(easingFunction: EasingFunction | EasingFunctionFactory): this {
    this.easingV = easingFunction;
    return this;
  }

  static rotate<T extends typeof AnimationConfigBuilder>(this: T, degree: string): InstanceType<T> {
    return this.createInstance().rotate(degree) as InstanceType<T>;
  }

  rotate(degree: string): this {
    this.rotateV = degree;
    return this;
  }

  static springify<T extends typeof AnimationConfigBuilder>(
    this: T,
    duration?: number
  ): InstanceType<T> {
    return this.createInstance().springify(duration) as InstanceType<T>;
  }

  springify(duration?: number): this {
    this.type = withSpring as unknown as AnimationFunction;
    this.dampingV = this.dampingV ?? 10;
    this.stiffnessV = this.stiffnessV ?? 100;
    this.massV = this.massV ?? 1;
    if (duration !== undefined) {
      this.durationV = duration;
    }
    return this;
  }

  static dampingRatio<T extends typeof AnimationConfigBuilder>(
    this: T,
    dampingRatio: number
  ): InstanceType<T> {
    return this.createInstance().dampingRatio(dampingRatio) as InstanceType<T>;
  }

  dampingRatio(value: number): this {
    this.dampingRatioV = value;
    return this;
  }

  static damping<T extends typeof AnimationConfigBuilder>(
    this: T,
    value: number
  ): InstanceType<T> {
    return this.createInstance().damping(value) as InstanceType<T>;
  }

  damping(damping: number): this {
    this.dampingV = damping;
    return this;
  }

  static mass<T extends typeof AnimationConfigBuilder>(this: T, mass: number): InstanceType<T> {
    return this.createInstance().mass(mass) as InstanceType<T>;
  }

  mass(mass: number): this {
    this.massV = mass;
    return this;
  }

  static stiffness<T extends typeof AnimationConfigBuilder>(
    this: T,
    stiffness: number
  ): InstanceType<T> {
    return this.createInstance().stiffness(stiffness) as InstanceType<T>;
  }

  stiffness(stiffness: number): this {
    this.stiffnessV = stiffness;
    return this;
  }

  static overshootClamping<T extends typeof AnimationConfigBuilder>(
    this: T,
    overshootClamping: boolean
  ): InstanceType<T> {
    return this.createInstance().overshootClamping(overshootClamping) as InstanceType<T>;
  }

  overshootClamping(overshootClamping: boolean): this {
    this.overshootClampingV = overshootClamping;
    return this;
  }

  static restDisplacementThreshold<T extends typeof AnimationConfigBuilder>(
    this: T,
    _restDisplacementThreshold: number
  ): InstanceType<T> {
    return this.createInstance() as InstanceType<T>;
  }

  restDisplacementThreshold(_restDisplacementThreshold: number): this {
    return this;
  }

  static restSpeedThreshold<T extends typeof AnimationConfigBuilder>(
    this: T,
    _restSpeedThreshold: number
  ): InstanceType<T> {
    return this.createInstance() as InstanceType<T>;
  }

  restSpeedThreshold(_restSpeedThreshold: number): this {
    return this;
  }

  static energyThreshold<T extends typeof AnimationConfigBuilder>(
    this: T,
    energyThreshold: number
  ): InstanceType<T> {
    return this.createInstance().energyThreshold(energyThreshold) as InstanceType<T>;
  }

  energyThreshold(energyThreshold: number): this {
    this.energyThresholdV = energyThreshold;
    return this;
  }

  /** Animation factory plus the configuration it should be called with. */
  getAnimationAndConfig(): LayoutAnimationAndConfig {
    const duration = this.getDuration();
    const easing = this.easingV ?? Easing.inOut(Easing.quad);
    const config: BaseBuilderAnimationConfig = {
      duration,
      easing,
      damping: this.dampingV,
      dampingRatio: this.dampingRatioV,
      mass: this.massV,
      stiffness: this.stiffnessV,
      overshootClamping: this.overshootClampingV,
      energyThreshold: this.energyThresholdV,
    };
    if (this.type !== undefined) {
      return [this.type, config];
    }
    return [withTiming as unknown as AnimationFunction, config];
  }

  /** Builds an animation for `toValue` using this builder's configuration. */
  animationFor(toValue: number): unknown {
    const [animationFactory, config] = this.getAnimationAndConfig();
    const reduceMotion = getReduceMotionForAnimation(this.reduceMotionV);
    const produced = animationFactory(toValue, {
      ...config,
      reduceMotion: this.reduceMotionV,
      ...(this.type === undefined ? { easing: config.easing } : {}),
    });
    void reduceMotion;
    return this.getDelayFunction()(produced);
  }
}

export class ComplexAnimationBuilder<TValues = StyleProps> extends AnimationConfigBuilder {
  initialValues?: Partial<TValues>;

  targetValues?: Partial<TValues>;

  static withInitialValues<TValues>(
    this: typeof ComplexAnimationBuilder,
    values: Partial<TValues>
  ): ComplexAnimationBuilder<TValues> {
    return (
      this.createInstance() as ComplexAnimationBuilder<TValues>
    ).withInitialValues(values);
  }

  withInitialValues(values: Partial<TValues>): this {
    this.initialValues = values;
    return this;
  }

  withTargetValues(values: Partial<TValues>): this {
    this.targetValues = values;
    return this;
  }
}

/* ------------------------------------------------------------------------- */
/* Entering / exiting presets                                                 */
/* ------------------------------------------------------------------------- */

type PresetValues = EntryAnimationsValues & Record<string, number>;

type PresetDefinition = {
  readonly name: string;
  readonly initial: (values: PresetValues) => StyleProps;
  readonly animations: (values: PresetValues, builder: AnimationConfigBuilder) => StyleProps;
};

function makePresetClass(definition: PresetDefinition): typeof ComplexAnimationBuilder {
  class PresetBuilder extends ComplexAnimationBuilder {
    static presetName = definition.name;

    static createInstance<T extends typeof BaseAnimationBuilder>(this: T): InstanceType<T> {
      return new this() as InstanceType<T>;
    }

    build(): EntryExitAnimationFunction | LayoutAnimationFunction {
      const builder = this;
      return (values: LayoutAnimationValues): LayoutAnimation => {
        const presetValues = values as unknown as PresetValues;
        return {
          initialValues: definition.initial(presetValues),
          animations: definition.animations(presetValues, builder),
          callback: builder.callbackV,
        };
      };
    }
  }
  return PresetBuilder as unknown as typeof ComplexAnimationBuilder;
}

const ENTERING_PRESETS: PresetDefinition[] = [
  {
    name: 'FadeIn',
    initial: () => ({ opacity: 0 }),
    animations: (_values, builder) => ({ opacity: builder.animationFor(1) }),
  },
  {
    name: 'FadeInRight',
    initial: (values) => ({ opacity: 0, translateX: values.targetOriginX + values.windowWidth * 0 }),
    animations: (_values, builder) => ({ opacity: builder.animationFor(1), translateX: builder.animationFor(0) }),
  },
  {
    name: 'FadeInLeft',
    initial: (values) => ({ opacity: 0, translateX: -values.targetOriginX - values.targetWidth }),
    animations: (_values, builder) => ({ opacity: builder.animationFor(1), translateX: builder.animationFor(0) }),
  },
  {
    name: 'FadeInUp',
    initial: (values) => ({ opacity: 0, translateY: values.windowHeight - values.targetOriginY }),
    animations: (_values, builder) => ({ opacity: builder.animationFor(1), translateY: builder.animationFor(0) }),
  },
  {
    name: 'FadeInDown',
    initial: (values) => ({ opacity: 0, translateY: -values.targetOriginY - values.targetHeight }),
    animations: (_values, builder) => ({ opacity: builder.animationFor(1), translateY: builder.animationFor(0) }),
  },
  {
    name: 'SlideInRight',
    initial: (values) => ({ originX: values.windowWidth }),
    animations: (values, builder) => ({ originX: builder.animationFor(values.targetOriginX) }),
  },
  {
    name: 'SlideInLeft',
    initial: (values) => ({ originX: -values.targetWidth }),
    animations: (values, builder) => ({ originX: builder.animationFor(values.targetOriginX) }),
  },
  {
    name: 'SlideInUp',
    initial: (values) => ({ originY: values.windowHeight }),
    animations: (values, builder) => ({ originY: builder.animationFor(values.targetOriginY) }),
  },
  {
    name: 'SlideInDown',
    initial: (values) => ({ originY: values.windowHeight }),
    animations: (values, builder) => ({ originY: builder.animationFor(values.targetOriginY) }),
  },
  {
    name: 'ZoomIn',
    initial: () => ({ scale: 0 }),
    animations: (_values, builder) => ({ scale: builder.animationFor(1) }),
  },
  {
    name: 'ZoomInRotate',
    initial: () => ({ scale: 0, rotate: '0.3rad' }),
    animations: (_values, builder) => ({ scale: builder.animationFor(1), rotate: builder.animationFor(0) }),
  },
  {
    name: 'ZoomInEasyUp',
    initial: (values) => ({ transform: [{ translateY: values.targetHeight }] } as StyleProps),
    animations: (_values, builder) => ({ transform: [{ translateY: builder.animationFor(0) }] } as StyleProps),
  },
  {
    name: 'ZoomInEasyDown',
    initial: (values) => ({ transform: [{ translateY: -values.targetHeight }] } as StyleProps),
    animations: (_values, builder) => ({ transform: [{ translateY: builder.animationFor(0) }] } as StyleProps),
  },
  {
    name: 'ZoomInLeft',
    initial: (values) => ({ originX: -values.targetWidth, scale: 0 }),
    animations: (values, builder) => ({
      originX: builder.animationFor(values.targetOriginX),
      scale: builder.animationFor(1),
    }),
  },
  {
    name: 'ZoomInRight',
    initial: (values) => ({ originX: values.windowWidth, scale: 0 }),
    animations: (values, builder) => ({
      originX: builder.animationFor(values.targetOriginX),
      scale: builder.animationFor(1),
    }),
  },
  {
    name: 'ZoomInUp',
    initial: (values) => ({ originY: values.windowHeight, scale: 0 }),
    animations: (values, builder) => ({
      originY: builder.animationFor(values.targetOriginY),
      scale: builder.animationFor(1),
    }),
  },
  {
    name: 'ZoomInDown',
    initial: (values) => ({ originY: -values.targetHeight, scale: 0 }),
    animations: (values, builder) => ({
      originY: builder.animationFor(values.targetOriginY),
      scale: builder.animationFor(1),
    }),
  },
  {
    name: 'BounceIn',
    initial: () => ({ scale: 0 }),
    animations: (_values, builder) => ({
      scale: withRepeat(withSpring(1, { damping: 15, stiffness: 120 }), 1, false, asCallback(builder.callbackV)),
    }),
  },
  {
    name: 'BounceInDown',
    initial: (values) => ({ originY: -values.targetHeight }),
    animations: (values, builder) => ({ originY: builder.animationFor(values.targetOriginY) }),
  },
  {
    name: 'BounceInUp',
    initial: (values) => ({ originY: values.windowHeight }),
    animations: (values, builder) => ({ originY: builder.animationFor(values.targetOriginY) }),
  },
  {
    name: 'BounceInLeft',
    initial: (values) => ({ originX: -values.targetWidth }),
    animations: (values, builder) => ({ originX: builder.animationFor(values.targetOriginX) }),
  },
  {
    name: 'BounceInRight',
    initial: (values) => ({ originX: values.windowWidth }),
    animations: (values, builder) => ({ originX: builder.animationFor(values.targetOriginX) }),
  },
  {
    name: 'FlipInXUp',
    initial: () => ({ rotateX: '90deg', perspective: 1000 }),
    animations: (_values, builder) => ({ rotateX: builder.animationFor(0) }),
  },
  {
    name: 'FlipInXDown',
    initial: () => ({ rotateX: '-90deg', perspective: 1000 }),
    animations: (_values, builder) => ({ rotateX: builder.animationFor(0) }),
  },
  {
    name: 'FlipInYLeft',
    initial: () => ({ rotateY: '90deg', perspective: 1000 }),
    animations: (_values, builder) => ({ rotateY: builder.animationFor(0) }),
  },
  {
    name: 'FlipInYRight',
    initial: () => ({ rotateY: '-90deg', perspective: 1000 }),
    animations: (_values, builder) => ({ rotateY: builder.animationFor(0) }),
  },
  {
    name: 'FlipInEasyX',
    initial: () => ({ rotateX: '90deg' }),
    animations: (_values, builder) => ({ rotateX: builder.animationFor(0) }),
  },
  {
    name: 'FlipInEasyY',
    initial: () => ({ rotateY: '90deg' }),
    animations: (_values, builder) => ({ rotateY: builder.animationFor(0) }),
  },
  {
    name: 'LightSpeedInLeft',
    initial: () => ({ translateX: -PERCENT_BASE, skewX: '-45deg', opacity: 0 }),
    animations: (_values, builder) => ({
      translateX: builder.animationFor(0),
      skewX: builder.animationFor(0),
      opacity: builder.animationFor(1),
    }),
  },
  {
    name: 'LightSpeedInRight',
    initial: () => ({ translateX: PERCENT_BASE, skewX: '45deg', opacity: 0 }),
    animations: (_values, builder) => ({
      translateX: builder.animationFor(0),
      skewX: builder.animationFor(0),
      opacity: builder.animationFor(1),
    }),
  },
  {
    name: 'PinwheelIn',
    initial: () => ({ scale: 0, rotate: '5rad' }),
    animations: (_values, builder) => ({ scale: builder.animationFor(1), rotate: builder.animationFor(0) }),
  },
  {
    name: 'RollInLeft',
    initial: (values) => ({ translateX: -values.targetWidth, rotate: '-180deg', opacity: 0 }),
    animations: (_values, builder) => ({
      translateX: builder.animationFor(0),
      rotate: builder.animationFor(0),
      opacity: builder.animationFor(1),
    }),
  },
  {
    name: 'RollInRight',
    initial: (values) => ({ translateX: values.targetWidth, rotate: '180deg', opacity: 0 }),
    animations: (_values, builder) => ({
      translateX: builder.animationFor(0),
      rotate: builder.animationFor(0),
      opacity: builder.animationFor(1),
    }),
  },
  {
    name: 'RotateInDownLeft',
    initial: (values) => ({ translateX: -values.targetWidth, rotate: '-90deg', opacity: 0 }),
    animations: (_values, builder) => ({
      translateX: builder.animationFor(0),
      rotate: builder.animationFor(0),
      opacity: builder.animationFor(1),
    }),
  },
  {
    name: 'RotateInDownRight',
    initial: (values) => ({ translateX: values.targetWidth, rotate: '90deg', opacity: 0 }),
    animations: (_values, builder) => ({
      translateX: builder.animationFor(0),
      rotate: builder.animationFor(0),
      opacity: builder.animationFor(1),
    }),
  },
  {
    name: 'RotateInUpLeft',
    initial: (values) => ({ translateY: values.targetHeight, rotate: '-90deg', opacity: 0 }),
    animations: (_values, builder) => ({
      translateY: builder.animationFor(0),
      rotate: builder.animationFor(0),
      opacity: builder.animationFor(1),
    }),
  },
  {
    name: 'RotateInUpRight',
    initial: (values) => ({ translateY: values.targetHeight, rotate: '90deg', opacity: 0 }),
    animations: (_values, builder) => ({
      translateY: builder.animationFor(0),
      rotate: builder.animationFor(0),
      opacity: builder.animationFor(1),
    }),
  },
  {
    name: 'StretchInX',
    initial: () => ({ scaleX: 0 }),
    animations: (_values, builder) => ({ scaleX: builder.animationFor(1) }),
  },
  {
    name: 'StretchInY',
    initial: () => ({ scaleY: 0 }),
    animations: (_values, builder) => ({ scaleY: builder.animationFor(1) }),
  },
];

const EXITING_PRESETS: PresetDefinition[] = [
  {
    name: 'FadeOut',
    initial: () => ({ opacity: 1 }),
    animations: (_values, builder) => ({ opacity: builder.animationFor(0) }),
  },
  {
    name: 'FadeOutRight',
    initial: () => ({ opacity: 1, translateX: 0 }),
    animations: (values, builder) => ({
      opacity: builder.animationFor(0),
      translateX: builder.animationFor(values.currentOriginX + values.windowWidth),
    }),
  },
  {
    name: 'FadeOutLeft',
    initial: () => ({ opacity: 1, translateX: 0 }),
    animations: (values, builder) => ({
      opacity: builder.animationFor(0),
      translateX: builder.animationFor(-values.currentOriginX - values.currentWidth),
    }),
  },
  {
    name: 'FadeOutUp',
    initial: () => ({ opacity: 1, translateY: 0 }),
    animations: (values, builder) => ({
      opacity: builder.animationFor(0),
      translateY: builder.animationFor(-values.currentOriginY - values.currentHeight),
    }),
  },
  {
    name: 'FadeOutDown',
    initial: () => ({ opacity: 1, translateY: 0 }),
    animations: (values, builder) => ({
      opacity: builder.animationFor(0),
      translateY: builder.animationFor(values.windowHeight - values.currentOriginY),
    }),
  },
  {
    name: 'SlideOutRight',
    initial: () => ({ originX: 0 }),
    animations: (values, builder) => ({ originX: builder.animationFor(values.currentOriginX + values.windowWidth) }),
  },
  {
    name: 'SlideOutLeft',
    initial: () => ({ originX: 0 }),
    animations: (values, builder) => ({ originX: builder.animationFor(values.currentOriginX - values.currentWidth) }),
  },
  {
    name: 'SlideOutUp',
    initial: () => ({ originY: 0 }),
    animations: (values, builder) => ({ originY: builder.animationFor(values.currentOriginY - values.currentHeight) }),
  },
  {
    name: 'SlideOutDown',
    initial: () => ({ originY: 0 }),
    animations: (values, builder) => ({ originY: builder.animationFor(values.currentOriginY + values.windowHeight) }),
  },
  {
    name: 'ZoomOut',
    initial: () => ({ scale: 1 }),
    animations: (_values, builder) => ({ scale: builder.animationFor(0) }),
  },
  {
    name: 'ZoomOutRotate',
    initial: () => ({ scale: 1, rotate: '0rad' }),
    animations: (_values, builder) => ({ scale: builder.animationFor(0), rotate: builder.animationFor('0.3rad' as never) }),
  },
  {
    name: 'ZoomOutEasyUp',
    initial: () => ({ transform: [{ translateY: 0 }] } as StyleProps),
    animations: (values, builder) => ({ transform: [{ translateY: builder.animationFor(values.currentHeight) }] } as StyleProps),
  },
  {
    name: 'ZoomOutEasyDown',
    initial: () => ({ transform: [{ translateY: 0 }] } as StyleProps),
    animations: (values, builder) => ({ transform: [{ translateY: builder.animationFor(-values.currentHeight) }] } as StyleProps),
  },
  {
    name: 'ZoomOutLeft',
    initial: () => ({ originX: 0, scale: 1 }),
    animations: (values, builder) => ({
      originX: builder.animationFor(values.currentOriginX - values.currentWidth),
      scale: builder.animationFor(0),
    }),
  },
  {
    name: 'ZoomOutRight',
    initial: () => ({ originX: 0, scale: 1 }),
    animations: (values, builder) => ({
      originX: builder.animationFor(values.currentOriginX + values.windowWidth),
      scale: builder.animationFor(0),
    }),
  },
  {
    name: 'ZoomOutUp',
    initial: () => ({ originY: 0, scale: 1 }),
    animations: (values, builder) => ({
      originY: builder.animationFor(values.currentOriginY - values.currentHeight),
      scale: builder.animationFor(0),
    }),
  },
  {
    name: 'ZoomOutDown',
    initial: () => ({ originY: 0, scale: 1 }),
    animations: (values, builder) => ({
      originY: builder.animationFor(values.currentOriginY + values.windowHeight),
      scale: builder.animationFor(0),
    }),
  },
  {
    name: 'BounceOut',
    initial: () => ({ scale: 1 }),
    animations: (_values, builder) => ({
      scale: withSequence(
        withTiming(1.1, { duration: 100 }),
        withTiming(0.9, { duration: 100 }, asCallback(builder.callbackV)),
        withTiming(0, { duration: 100 })
      ),
    }),
  },
  {
    name: 'BounceOutDown',
    initial: () => ({ originY: 0 }),
    animations: (values, builder) => ({ originY: builder.animationFor(values.currentOriginY + values.windowHeight) }),
  },
  {
    name: 'BounceOutUp',
    initial: () => ({ originY: 0 }),
    animations: (values, builder) => ({ originY: builder.animationFor(values.currentOriginY - values.currentHeight) }),
  },
  {
    name: 'BounceOutLeft',
    initial: () => ({ originX: 0 }),
    animations: (values, builder) => ({ originX: builder.animationFor(values.currentOriginX - values.currentWidth) }),
  },
  {
    name: 'BounceOutRight',
    initial: () => ({ originX: 0 }),
    animations: (values, builder) => ({ originX: builder.animationFor(values.currentOriginX + values.windowWidth) }),
  },
  {
    name: 'FlipOutXUp',
    initial: () => ({ rotateX: '0deg', perspective: 1000 }),
    animations: (_values, builder) => ({ rotateX: builder.animationFor('90deg' as never) }),
  },
  {
    name: 'FlipOutXDown',
    initial: () => ({ rotateX: '0deg', perspective: 1000 }),
    animations: (_values, builder) => ({ rotateX: builder.animationFor('-90deg' as never) }),
  },
  {
    name: 'FlipOutYLeft',
    initial: () => ({ rotateY: '0deg', perspective: 1000 }),
    animations: (_values, builder) => ({ rotateY: builder.animationFor('90deg' as never) }),
  },
  {
    name: 'FlipOutYRight',
    initial: () => ({ rotateY: '0deg', perspective: 1000 }),
    animations: (_values, builder) => ({ rotateY: builder.animationFor('-90deg' as never) }),
  },
  {
    name: 'FlipOutEasyX',
    initial: () => ({ rotateX: '0deg' }),
    animations: (_values, builder) => ({ rotateX: builder.animationFor('90deg' as never) }),
  },
  {
    name: 'FlipOutEasyY',
    initial: () => ({ rotateY: '0deg' }),
    animations: (_values, builder) => ({ rotateY: builder.animationFor('90deg' as never) }),
  },
  {
    name: 'LightSpeedOutLeft',
    initial: () => ({ translateX: 0, skewX: '0deg', opacity: 1 }),
    animations: (_values, builder) => ({
      translateX: builder.animationFor(-PERCENT_BASE),
      skewX: builder.animationFor('-45deg' as never),
      opacity: builder.animationFor(0),
    }),
  },
  {
    name: 'LightSpeedOutRight',
    initial: () => ({ translateX: 0, skewX: '0deg', opacity: 1 }),
    animations: (_values, builder) => ({
      translateX: builder.animationFor(PERCENT_BASE),
      skewX: builder.animationFor('45deg' as never),
      opacity: builder.animationFor(0),
    }),
  },
  {
    name: 'PinwheelOut',
    initial: () => ({ scale: 1, rotate: '0rad' }),
    animations: (_values, builder) => ({ scale: builder.animationFor(0), rotate: builder.animationFor('5rad' as never) }),
  },
  {
    name: 'RollOutLeft',
    initial: () => ({ translateX: 0, rotate: '0deg', opacity: 1 }),
    animations: (values, builder) => ({
      translateX: builder.animationFor(-values.currentWidth),
      rotate: builder.animationFor('-180deg' as never),
      opacity: builder.animationFor(0),
    }),
  },
  {
    name: 'RollOutRight',
    initial: () => ({ translateX: 0, rotate: '0deg', opacity: 1 }),
    animations: (values, builder) => ({
      translateX: builder.animationFor(values.currentWidth),
      rotate: builder.animationFor('180deg' as never),
      opacity: builder.animationFor(0),
    }),
  },
  {
    name: 'RotateOutDownLeft',
    initial: () => ({ translateX: 0, rotate: '0deg', opacity: 1 }),
    animations: (values, builder) => ({
      translateX: builder.animationFor(-values.currentWidth),
      rotate: builder.animationFor('-90deg' as never),
      opacity: builder.animationFor(0),
    }),
  },
  {
    name: 'RotateOutDownRight',
    initial: () => ({ translateX: 0, rotate: '0deg', opacity: 1 }),
    animations: (values, builder) => ({
      translateX: builder.animationFor(values.currentWidth),
      rotate: builder.animationFor('90deg' as never),
      opacity: builder.animationFor(0),
    }),
  },
  {
    name: 'RotateOutUpLeft',
    initial: () => ({ translateY: 0, rotate: '0deg', opacity: 1 }),
    animations: (values, builder) => ({
      translateY: builder.animationFor(values.currentHeight),
      rotate: builder.animationFor('-90deg' as never),
      opacity: builder.animationFor(0),
    }),
  },
  {
    name: 'RotateOutUpRight',
    initial: () => ({ translateY: 0, rotate: '0deg', opacity: 1 }),
    animations: (values, builder) => ({
      translateY: builder.animationFor(values.currentHeight),
      rotate: builder.animationFor('90deg' as never),
      opacity: builder.animationFor(0),
    }),
  },
  {
    name: 'StretchOutX',
    initial: () => ({ scaleX: 1 }),
    animations: (_values, builder) => ({ scaleX: builder.animationFor(0) }),
  },
  {
    name: 'StretchOutY',
    initial: () => ({ scaleY: 1 }),
    animations: (_values, builder) => ({ scaleY: builder.animationFor(0) }),
  },
];

function presetNameToExportKey(name: string): string {
  return name;
}

const presets = new Map<string, typeof ComplexAnimationBuilder>();
for (const definition of [...ENTERING_PRESETS, ...EXITING_PRESETS]) {
  presets.set(presetNameToExportKey(definition.name), makePresetClass(definition));
}

/** Looks up a generated entering/exiting preset class by name. */
export function getPresetBuilder(name: string): typeof ComplexAnimationBuilder | null {
  return presets.get(name) ?? null;
}

/* ------------------------------------------------------------------------- */
/* Layout transitions                                                         */
/* ------------------------------------------------------------------------- */

export class LinearTransition extends AnimationConfigBuilder implements ILayoutAnimationBuilder {
  static presetName = 'LinearTransition';

  static createInstance<T extends typeof BaseAnimationBuilder>(this: T): InstanceType<T> {
    return new this() as InstanceType<T>;
  }

  build = (): LayoutAnimationFunction => (values: LayoutAnimationValues): LayoutAnimation => {
    const originX = this.animationFor(values.targetOriginX);
    const originY = this.animationFor(values.targetOriginY);
    const width = this.animationFor(values.targetWidth);
    const height = this.animationFor(values.targetHeight);
    return {
      initialValues: {
        originX: values.currentOriginX,
        originY: values.currentOriginY,
        width: values.currentWidth,
        height: values.currentHeight,
      },
      animations: { originX, originY, width, height },
      callback: this.callbackV,
    };
  };
}

/** @deprecated Use {@link LinearTransition} instead. */
export const Layout = LinearTransition;

export class CurvedTransition extends BaseAnimationBuilder implements ILayoutAnimationBuilder {
  static presetName = 'CurvedTransition';

  easingXV: EasingFunction | EasingFunctionFactory = Easing.inOut(Easing.ease);

  easingYV: EasingFunction | EasingFunctionFactory = Easing.inOut(Easing.ease);

  easingWidthV: EasingFunction | EasingFunctionFactory = Easing.inOut(Easing.ease);

  easingHeightV: EasingFunction | EasingFunctionFactory = Easing.inOut(Easing.ease);

  static createInstance<T extends typeof BaseAnimationBuilder>(this: T): InstanceType<T> {
    return new this() as InstanceType<T>;
  }

  static easingX(easing: EasingFunction | EasingFunctionFactory): CurvedTransition {
    return new CurvedTransition().easingX(easing);
  }

  easingX(easing: EasingFunction | EasingFunctionFactory): CurvedTransition {
    this.easingXV = easing;
    return this;
  }

  static easingY(easing: EasingFunction | EasingFunctionFactory): CurvedTransition {
    return new CurvedTransition().easingY(easing);
  }

  easingY(easing: EasingFunction | EasingFunctionFactory): CurvedTransition {
    this.easingYV = easing;
    return this;
  }

  static easingWidth(easing: EasingFunction | EasingFunctionFactory): CurvedTransition {
    return new CurvedTransition().easingWidth(easing);
  }

  easingWidth(easing: EasingFunction | EasingFunctionFactory): CurvedTransition {
    this.easingWidthV = easing;
    return this;
  }

  static easingHeight(easing: EasingFunction | EasingFunctionFactory): CurvedTransition {
    return new CurvedTransition().easingHeight(easing);
  }

  easingHeight(easing: EasingFunction | EasingFunctionFactory): CurvedTransition {
    this.easingHeightV = easing;
    return this;
  }

  build = (): LayoutAnimationFunction => (values: LayoutAnimationValues): LayoutAnimation => {
    const duration = this.getDuration();
    const options = { duration, reduceMotion: this.reduceMotionV };
    return {
      initialValues: {
        originX: values.currentOriginX,
        originY: values.currentOriginY,
        width: values.currentWidth,
        height: values.currentHeight,
      },
      animations: {
        originX: withTiming(values.targetOriginX, { ...options, easing: this.easingXV }),
        originY: withTiming(values.targetOriginY, { ...options, easing: this.easingYV }),
        width: withTiming(values.targetWidth, { ...options, easing: this.easingWidthV }),
        height: withTiming(values.targetHeight, { ...options, easing: this.easingHeightV }),
      },
      callback: this.callbackV,
    };
  };
}

export class SequencedTransition extends BaseAnimationBuilder implements ILayoutAnimationBuilder {
  static presetName = 'SequencedTransition';

  reversed = false;

  static createInstance<T extends typeof BaseAnimationBuilder>(this: T): InstanceType<T> {
    return new this() as InstanceType<T>;
  }

  static reverse(): SequencedTransition {
    return new SequencedTransition().reverse();
  }

  reverse(): SequencedTransition {
    this.reversed = true;
    return this;
  }

  build = (): LayoutAnimationFunction => (values: LayoutAnimationValues): LayoutAnimation => {
    const duration = this.getDuration();
    const first = { duration: duration / 2, reduceMotion: this.reduceMotionV };
    const second = { duration: duration / 2, reduceMotion: this.reduceMotionV };
    const widthFirst = !this.reversed;
    return {
      initialValues: {
        originX: values.currentOriginX,
        originY: values.currentOriginY,
        width: values.currentWidth,
        height: values.currentHeight,
      },
      animations: {
        originX: widthFirst
          ? withSequence(withTiming(values.targetOriginX, first), withTiming(values.targetOriginX, second))
          : withSequence(withTiming(values.currentOriginX, first), withTiming(values.targetOriginX, second)),
        originY: withTiming(values.targetOriginY, second),
        width: widthFirst
          ? withTiming(values.targetWidth, first)
          : withTiming(values.targetWidth, second),
        height: withTiming(values.targetHeight, second),
      },
      callback: this.callbackV,
    };
  };
}

export class FadingTransition extends BaseAnimationBuilder implements ILayoutAnimationBuilder {
  static presetName = 'FadingTransition';

  static createInstance<T extends typeof BaseAnimationBuilder>(this: T): InstanceType<T> {
    return new this() as InstanceType<T>;
  }

  build = (): LayoutAnimationFunction => (values: LayoutAnimationValues): LayoutAnimation => ({
    initialValues: {
      opacity: 1,
      originX: values.currentOriginX,
      originY: values.currentOriginY,
      width: values.currentWidth,
      height: values.currentHeight,
    },
    animations: {
      opacity: withSequence(
        withTiming(0, { duration: this.getDuration() / 2, reduceMotion: this.reduceMotionV }),
        withTiming(1, { duration: this.getDuration() / 2, reduceMotion: this.reduceMotionV })
      ),
      originX: values.targetOriginX,
      originY: values.targetOriginY,
      width: values.targetWidth,
      height: values.targetHeight,
    },
    callback: this.callbackV,
  });
}

export class JumpingTransition extends BaseAnimationBuilder implements ILayoutAnimationBuilder {
  static presetName = 'JumpingTransition';

  static createInstance<T extends typeof BaseAnimationBuilder>(this: T): InstanceType<T> {
    return new this() as InstanceType<T>;
  }

  build = (): LayoutAnimationFunction => (values: LayoutAnimationValues): LayoutAnimation => ({
    initialValues: {
      originX: values.currentOriginX,
      originY: values.currentOriginY,
      width: values.currentWidth,
      height: values.currentHeight,
    },
    animations: {
      originX: withTiming(values.targetOriginX, {
        duration: this.getDuration(),
        reduceMotion: this.reduceMotionV,
      }),
      originY: withSequence(
        withTiming(
          Math.min(values.targetOriginY, values.currentOriginY) - 20,
          { duration: this.getDuration() / 2, reduceMotion: this.reduceMotionV }
        ),
        withTiming(values.targetOriginY, {
          duration: this.getDuration() / 2,
          reduceMotion: this.reduceMotionV,
        })
      ),
      width: withTiming(values.targetWidth, {
        duration: this.getDuration(),
        reduceMotion: this.reduceMotionV,
      }),
      height: withTiming(values.targetHeight, {
        duration: this.getDuration(),
        reduceMotion: this.reduceMotionV,
      }),
    },
    callback: this.callbackV,
  });
}

export class EntryExitTransition extends BaseAnimationBuilder implements ILayoutAnimationBuilder {
  static presetName = 'EntryExitTransition';

  enteringV: BaseAnimationBuilder | typeof BaseAnimationBuilder = BaseAnimationBuilder;

  exitingV: BaseAnimationBuilder | typeof BaseAnimationBuilder = BaseAnimationBuilder;

  static createInstance<T extends typeof BaseAnimationBuilder>(this: T): InstanceType<T> {
    return new this() as InstanceType<T>;
  }

  static entering(
    animation: BaseAnimationBuilder | typeof BaseAnimationBuilder
  ): EntryExitTransition {
    return new EntryExitTransition().entering(animation);
  }

  entering(animation: BaseAnimationBuilder | typeof BaseAnimationBuilder): EntryExitTransition {
    this.enteringV = animation;
    return this;
  }

  static exiting(animation: BaseAnimationBuilder | typeof BaseAnimationBuilder): EntryExitTransition {
    return new EntryExitTransition().exiting(animation);
  }

  exiting(animation: BaseAnimationBuilder | typeof BaseAnimationBuilder): EntryExitTransition {
    this.exitingV = animation;
    return this;
  }

  build = (): LayoutAnimationFunction => (values: LayoutAnimationValues): LayoutAnimation => ({
    initialValues: {
      originX: values.currentOriginX,
      originY: values.currentOriginY,
      width: values.currentWidth,
      height: values.currentHeight,
    },
    animations: {
      originX: withTiming(values.targetOriginX, {
        duration: this.getDuration(),
        reduceMotion: this.reduceMotionV,
      }),
      originY: withTiming(values.targetOriginY, {
        duration: this.getDuration(),
        reduceMotion: this.reduceMotionV,
      }),
      width: withTiming(values.targetWidth, {
        duration: this.getDuration(),
        reduceMotion: this.reduceMotionV,
      }),
      height: withTiming(values.targetHeight, {
        duration: this.getDuration(),
        reduceMotion: this.reduceMotionV,
      }),
    },
    callback: this.callbackV,
  });
}

/* ------------------------------------------------------------------------- */
/* Keyframes                                                                  */
/* ------------------------------------------------------------------------- */

interface ProcessedKeyframe {
  offset: number;
  style: StyleProps;
}

const MAX_KEYFRAMES = 128;

function keyframeOffset(key: string): number | null {
  if (key === 'from') {
    return 0;
  }
  if (key === 'to') {
    return 100;
  }
  const parsed = Number.parseFloat(key);
  if (!Number.isFinite(parsed) || parsed < 0 || parsed > 100) {
    return null;
  }
  return parsed;
}

/** Sorts and validates keyframe definitions. */
export function processKeyframes(definitions: ValidKeyframeProps): ProcessedKeyframe[] {
  const entries: ProcessedKeyframe[] = [];
  for (const [key, value] of Object.entries(definitions)) {
    if (key === 'from' || key === 'to' || /^\d+(\.\d+)?$/.test(key)) {
      const offset = keyframeOffset(key);
      if (offset === null) {
        logger.warn(`Keyframe: "${key}" is not a valid keyframe offset (expected 0-100).`);
        continue;
      }
      entries.push({ offset, style: (value ?? {}) as StyleProps });
    }
  }
  entries.sort((a, b) => a.offset - b.offset);
  if (entries.length > MAX_KEYFRAMES) {
    throw new Error(`[react-native-reanimated] a Keyframe supports at most ${MAX_KEYFRAMES} keys`);
  }
  if (entries.length === 0 || entries[0].offset !== 0) {
    entries.unshift({ offset: 0, style: {} });
  }
  if (entries[entries.length - 1].offset !== 100) {
    entries.push({ offset: 100, style: {} });
  }
  return entries;
}

export class ReanimatedKeyframe {
  readonly definitions: ValidKeyframeProps;

  durationV?: number;

  delayV?: number;

  reduceMotionV: ReduceMotion = ReduceMotion.System;

  callbackV?: (finished: boolean) => void;

  constructor(definitions: ValidKeyframeProps) {
    this.definitions = definitions;
  }

  duration(durationMs: number): ReanimatedKeyframe {
    this.durationV = durationMs;
    return this;
  }

  delay(delayMs: number): ReanimatedKeyframe {
    this.delayV = delayMs;
    return this;
  }

  reduceMotion(reduceMotionV: ReduceMotion): ReanimatedKeyframe {
    this.reduceMotionV = reduceMotionV;
    return this;
  }

  withCallback(callback: (finished: boolean) => void): ReanimatedKeyframe {
    this.callbackV = callback;
    return this;
  }

  /** `entering`/`exiting` prop value: evaluates to a layout animation. */
  build = (): EntryExitAnimationFunction =>
    (): LayoutAnimation => {
      const keyframes = processKeyframes(this.definitions);
      const duration = this.durationV ?? DEFAULT_LAYOUT_DURATION;
      const initialValues: StyleProps = {};
      const animations: StyleProps = {};
      const propertyNames = new Set<string>();
      for (const keyframe of keyframes) {
        for (const property of Object.keys(keyframe.style)) {
          if (property !== 'easing') {
            propertyNames.add(property);
          }
        }
      }
      for (const property of propertyNames) {
        const numericKeyframes = keyframes.filter(
          (keyframe) => typeof keyframe.style[property] === 'number'
        );
        if (numericKeyframes.length === 0) {
          const last = keyframes[keyframes.length - 1];
          animations[property] = last.style[property];
          continue;
        }
        initialValues[property] = numericKeyframes[0].style[property];
        const animationsList: unknown[] = [];
        for (let index = 1; index < numericKeyframes.length; index += 1) {
          const from = numericKeyframes[index - 1];
          const to = numericKeyframes[index];
          const segmentDuration = ((to.offset - from.offset) / 100) * duration;
          const easing = to.style.easing ?? from.style.easing ?? Easing.linear;
          animationsList.push(
            withTiming(to.style[property] as number, {
              duration: segmentDuration,
              easing: easing as never,
              reduceMotion: this.reduceMotionV,
            })
          );
        }
        animations[property] =
          animationsList.length === 1
            ? animationsList[0]
            : withSequence(...(animationsList as never[]));
      }
      if (this.delayV !== undefined && this.delayV > 0) {
        for (const property of Object.keys(animations)) {
          animations[property] = withDelay(this.delayV, animations[property] as never);
        }
      }
      return { initialValues, animations, callback: this.callbackV };
    };
}

export const Keyframe = ReanimatedKeyframe;

/* ------------------------------------------------------------------------- */
/* Registration with the host                                                 */
/* ------------------------------------------------------------------------- */

let layoutAnimationsEnabled = true;
let batch: LayoutAnimationBatchItem[] = [];

/** Enables or disables layout animations globally. */
export function enableLayoutAnimations(_flag: boolean, _isCallByUser = true): void {
  // Layout animations are always driven by the host in Reanimated 4; the flag is
  // kept for API compatibility and recorded for diagnostics.
  layoutAnimationsEnabled = _flag;
}

/** Whether layout animations are currently enabled (diagnostics). */
export function areLayoutAnimationsEnabled(): boolean {
  return layoutAnimationsEnabled;
}

interface NativeLayoutAnimationModule {
  configureLayoutAnimationBatch?: (batch: LayoutAnimationBatchItem[]) => void;
  setShouldAnimateExitingForTag?: (tag: number, shouldAnimate: boolean) => void;
}

function nativeModule(): NativeLayoutAnimationModule | null {
  return tryRequire<NativeLayoutAnimationModule>('react-native-reanimated/src/specs/NativeReanimatedModule');
}

/** Sends a batch of layout animation configurations to the host. */
export function configureLayoutAnimationBatch(items: LayoutAnimationBatchItem[]): void {
  batch = items;
  nativeModule()?.configureLayoutAnimationBatch?.(items);
}

/** Last batch handed to the host (diagnostics and tests). */
export function getLayoutAnimationBatch(): LayoutAnimationBatchItem[] {
  return batch;
}

/** Controls whether a specific view animates its exit. */
export function setShouldAnimateExitingForTag(
  viewTag: number | { __nativeTag?: number },
  shouldAnimate: boolean
): void {
  const tag = typeof viewTag === 'number' ? viewTag : (viewTag?.__nativeTag ?? -1);
  if (tag < 0) {
    return;
  }
  nativeModule()?.setShouldAnimateExitingForTag?.(tag, shouldAnimate);
}

/** Builds a builder if the value is one; returns the layout function otherwise. */
export function maybeBuild(
  layoutAnimationOrBuilder: unknown
): LayoutAnimationFunction | ReanimatedKeyframe | unknown {
  if (layoutAnimationOrBuilder === null || layoutAnimationOrBuilder === undefined) {
    return undefined;
  }
  if (layoutAnimationOrBuilder instanceof ReanimatedKeyframe) {
    return layoutAnimationOrBuilder;
  }
  if (
    typeof layoutAnimationOrBuilder === 'object' &&
    typeof (layoutAnimationOrBuilder as ILayoutAnimationBuilder).build === 'function'
  ) {
    return (layoutAnimationOrBuilder as ILayoutAnimationBuilder).build();
  }
  return layoutAnimationOrBuilder;
}

/** Warns when a layout animation and a style overwrite each other. */
export function checkStyleOverwriting(
  layoutAnimationOrBuilder: unknown,
  style: unknown,
  displayName: string,
  onWarn: () => void
): void {
  if (layoutAnimationOrBuilder === undefined || style === undefined) {
    return;
  }
  void displayName;
  onWarn();
}

export { LayoutAnimationType, withSequence, withTiming, withSpring, withDelay, withRepeat };
