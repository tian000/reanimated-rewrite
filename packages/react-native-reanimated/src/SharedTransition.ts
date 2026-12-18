/**
 * Shared element transitions.
 *
 * A `SharedTransition` describes how a view morphs from its position in one
 * screen into its position in another. The builder produces the layout animation
 * function the host evaluates with the snapshot values of both views.
 */
import type {
  EntryExitAnimationFunction,
  ILayoutAnimationBuilder,
  LayoutAnimation,
  LayoutAnimationAndConfig,
  LayoutAnimationFunction,
  StyleProps,
} from './commonTypes';
import { withDelay, withSpring, withTiming } from './animations';
import {
  AnimationConfigBuilder,
  BaseAnimationBuilder,
  type ComplexAnimationBuilder,
} from './layoutAnimations';

export type FadeContentConfig = {
  fadeOut?: { end?: number };
  fadeIn?: { duration?: number };
};

export type SharedTransitionContentFade = {
  fadeIn: EntryExitAnimationFunction;
  fadeOutEnd: number;
};

export enum SharedTransitionType {
  ANIMATION = 'animation',
  PROGRESS_ANIMATION = 'progressAnimation',
}

export type SharedTransitionAnimationsValues = Record<string, unknown> & {
  windowWidth: number;
  windowHeight: number;
};

export type CustomSharedTransitionAnimation = (
  values: SharedTransitionAnimationsValues
) => StyleProps;

export type ProgressSharedTransitionAnimation = (
  values: SharedTransitionAnimationsValues,
  progress: number
) => StyleProps;

/** `[styleProp, currentSnapshotKey, targetSnapshotKey]` triples. */
const TRANSITIONED_PROPERTIES = [
  ['originX', 'currentOriginX', 'targetOriginX'],
  ['originY', 'currentOriginY', 'targetOriginY'],
  ['width', 'currentWidth', 'targetWidth'],
  ['height', 'currentHeight', 'targetHeight'],
  ['borderRadius', 'currentBorderRadius', 'targetBorderRadius'],
  ['backgroundColor', 'currentBackgroundColor', 'targetBackgroundColor'],
  ['opacity', 'currentOpacity', 'targetOpacity'],
] as const;

export class SharedTransition extends AnimationConfigBuilder implements ILayoutAnimationBuilder {
  static presetName = 'SharedTransition';

  fadeContentV?: FadeContentConfig;

  #customAnimationFactory?: CustomSharedTransitionAnimation;

  #progressAnimationFactory?: ProgressSharedTransitionAnimation;

  #transitionType: SharedTransitionType = SharedTransitionType.ANIMATION;

  #initialValues?: StyleProps;

  static createInstance<T extends typeof BaseAnimationBuilder>(this: T): InstanceType<T> {
    return new this() as InstanceType<T>;
  }

  static fadeContent<T extends typeof SharedTransition>(
    this: T,
    config?: FadeContentConfig
  ): InstanceType<T> {
    return this.createInstance().fadeContent(config) as InstanceType<T>;
  }

  fadeContent(config?: FadeContentConfig): this {
    this.fadeContentV = config ?? {};
    return this;
  }

  followsTarget(): boolean {
    return this.#transitionType === SharedTransitionType.PROGRESS_ANIMATION;
  }

  buildContentFade(): SharedTransitionContentFade | undefined {
    if (this.fadeContentV === undefined) {
      return undefined;
    }
    const fadeOutEnd = this.fadeContentV.fadeOut?.end ?? 0.4;
    const fadeInDuration = this.fadeContentV.fadeIn?.duration ?? 300;
    return {
      fadeIn: (() => ({ initialValues: { opacity: 0 }, animations: { opacity: withTiming(1, { duration: fadeInDuration }) } })) as EntryExitAnimationFunction,
      fadeOutEnd,
    };
  }

  static custom(customAnimationFactory: CustomSharedTransitionAnimation): SharedTransition {
    return new SharedTransition().custom(customAnimationFactory);
  }

  custom(customAnimationFactory: CustomSharedTransitionAnimation): this {
    this.#customAnimationFactory = customAnimationFactory;
    return this;
  }

  static progressAnimation(
    progressAnimationFactory: ProgressSharedTransitionAnimation
  ): SharedTransition {
    return new SharedTransition()
      .progressAnimation(progressAnimationFactory)
      .defaultTransitionType(SharedTransitionType.PROGRESS_ANIMATION);
  }

  progressAnimation(progressAnimationFactory: ProgressSharedTransitionAnimation): this {
    this.#progressAnimationFactory = progressAnimationFactory;
    return this;
  }

  static defaultTransitionType(transitionType: SharedTransitionType): SharedTransition {
    return new SharedTransition().defaultTransitionType(transitionType);
  }

  defaultTransitionType(transitionType: SharedTransitionType): this {
    this.#transitionType = transitionType;
    return this;
  }

  static withInitialValues(values: StyleProps): SharedTransition {
    return new SharedTransition().withInitialValues(values);
  }

  withInitialValues(values: StyleProps): this {
    this.#initialValues = { ...(this.#initialValues ?? {}), ...values };
    return this;
  }

  static withTargetValues(values: StyleProps): SharedTransition {
    return new SharedTransition().withTargetValues(values);
  }

  withTargetValues(values: StyleProps): this {
    void values;
    return this;
  }

  getAnimationAndConfig(): LayoutAnimationAndConfig {
    if (this.isPhysicsBasedSpring()) {
      return [
        withSpring as never,
        { mass: this.massV, stiffness: this.stiffnessV, damping: this.dampingV },
      ];
    }
    return super.getAnimationAndConfig();
  }

  /** True when the builder was configured through the spring setters. */
  isPhysicsBasedSpring(): boolean {
    return this.dampingV !== undefined || this.stiffnessV !== undefined || this.massV !== undefined;
  }

  build = (): LayoutAnimationFunction => (values): LayoutAnimation => {
    const snapshot = values as unknown as SharedTransitionAnimationsValues;
    if (this.#customAnimationFactory !== undefined) {
      return {
        initialValues: {},
        animations: this.#customAnimationFactory(snapshot) as StyleProps,
        callback: this.callbackV,
      };
    }
    const duration = this.getDuration();
    const delay = this.getDelay();
    const animations: StyleProps = {};
    const initialValues: StyleProps = {};
    for (const [styleProp, currentKey, targetKey] of TRANSITIONED_PROPERTIES) {
      const target = snapshot[targetKey];
      const current = snapshot[currentKey];
      if (typeof current === 'number' && typeof target === 'number') {
        initialValues[styleProp] = current;
        const animation = this.isPhysicsBasedSpring()
          ? withSpring(target, {
              mass: this.massV,
              stiffness: this.stiffnessV,
              damping: this.dampingV,
              reduceMotion: this.reduceMotionV,
            })
          : withTiming(target, {
              duration,
              easing: this.easingV,
              reduceMotion: this.reduceMotionV,
            });
        animations[styleProp] = delay > 0 ? withDelay(delay, animation) : animation;
      }
    }
    return { initialValues, animations, callback: this.callbackV };
  };

  /** Style for a given transition progress (`progressAnimation` mode). */
  getProgressAnimation(): ProgressSharedTransitionAnimation {
    if (this.#progressAnimationFactory !== undefined) {
      return this.#progressAnimationFactory;
    }
    return (values, progress): StyleProps => {
      const style: StyleProps = {};
      for (const [styleProp, currentKey, targetKey] of TRANSITIONED_PROPERTIES) {
        const target = values[targetKey];
        const current = values[currentKey];
        if (typeof current === 'number' && typeof target === 'number') {
          style[styleProp] = current + (target - current) * progress;
        }
      }
      return style;
    };
  }
}

/** Kept for parity with the type-only export of `ComplexAnimationBuilder`. */
export type SharedTransitionBuilder = ComplexAnimationBuilder;
