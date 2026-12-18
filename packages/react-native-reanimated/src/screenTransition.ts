/**
 * Screen transitions (native stack integration).
 */
import type { MeasuredDimensions, ShadowNodeWrapper, SharedValue } from './commonTypes';
import { clamp, interpolate } from './interpolation';
import { tryRequire } from './internal/runtime';
import { logger } from './logger';

export type PanGestureHandlerEventPayload = {
  x: number;
  y: number;
  absoluteX: number;
  absoluteY: number;
  translationX: number;
  translationY: number;
  velocityX: number;
  velocityY: number;
};

export type AnimatedScreenTransition = {
  topScreenStyle: (
    event: PanGestureHandlerEventPayload,
    screenDimensions: MeasuredDimensions
  ) => Record<string, unknown>;
  belowTopScreenStyle: (
    event: PanGestureHandlerEventPayload,
    screenDimensions: MeasuredDimensions
  ) => Record<string, unknown>;
};

export type GoBackGesture =
  | 'swipeRight'
  | 'swipeLeft'
  | 'swipeUp'
  | 'swipeDown'
  | 'verticalSwipe'
  | 'horizontalSwipe'
  | 'twoDimensionalSwipe';

export type ScreenTransitionConfig = {
  stackTag: number;
  belowTopScreenId: number | ShadowNodeWrapper;
  topScreenId: number | ShadowNodeWrapper;
  screenTransition: AnimatedScreenTransition;
  sharedEvent: SharedValue<PanGestureHandlerEventPayload>;
  startingGesturePosition: SharedValue<PanGestureHandlerEventPayload>;
  onFinishAnimation?: () => void;
  isTransitionCanceled: boolean;
  goBackGesture: GoBackGesture;
  screenDimensions: MeasuredDimensions;
};

export type RNScreensTurboModuleType = {
  startTransition: (stackTag: number) => {
    topScreenId: number | ShadowNodeWrapper;
    belowTopScreenId: number | ShadowNodeWrapper;
    canStartTransition: boolean;
  };
  updateTransition: (stackTag: number, progress: number) => void;
  finishTransition: (stackTag: number, isCanceled: boolean) => void;
};

function turboModule(): RNScreensTurboModuleType | null {
  return tryRequire<RNScreensTurboModuleType>(
    'react-native-reanimated/src/screenTransition/RNScreensTurboModule'
  );
}

function progressOf(
  event: PanGestureHandlerEventPayload,
  screenDimensions: MeasuredDimensions,
  axis: 'x' | 'y'
): number {
  const translation = axis === 'x' ? event.translationX : event.translationY;
  const dimension = axis === 'x' ? screenDimensions.width : screenDimensions.height;
  if (dimension <= 0) {
    return 0;
  }
  return clamp(Math.abs(translation) / dimension, 0, 1);
}

function swipeStyle(
  event: PanGestureHandlerEventPayload,
  screenDimensions: MeasuredDimensions,
  axis: 'x' | 'y'
): Record<string, unknown> {
  const progress = progressOf(event, screenDimensions, axis);
  const direction = axis === 'x' ? Math.sign(event.translationX) : Math.sign(event.translationY);
  const dimension = axis === 'x' ? screenDimensions.width : screenDimensions.height;
  const translate = direction * progress * dimension;
  return axis === 'x' ? { transform: [{ translateX: translate }] } : { transform: [{ translateY: translate }] };
}

/** Ready-made screen transitions. */
export const ScreenTransition: {
  SwipeRight: AnimatedScreenTransition;
  SwipeLeft: AnimatedScreenTransition;
  SwipeDown: AnimatedScreenTransition;
  SwipeUp: AnimatedScreenTransition;
  Horizontal: AnimatedScreenTransition;
  Vertical: AnimatedScreenTransition;
  TwoDimensional: AnimatedScreenTransition;
  SwipeRightFade: AnimatedScreenTransition;
} = {
  SwipeRight: {
    topScreenStyle: (event, dimensions) => swipeStyle(event, dimensions, 'x'),
    belowTopScreenStyle: (event, dimensions) => {
      const progress = progressOf(event, dimensions, 'x');
      return { transform: [{ translateX: interpolate(progress, [0, 1], [-dimensions.width * 0.3, 0]) }] };
    },
  },
  SwipeLeft: {
    topScreenStyle: (event, dimensions) => swipeStyle(event, dimensions, 'x'),
    belowTopScreenStyle: (event, dimensions) => {
      const progress = progressOf(event, dimensions, 'x');
      return { transform: [{ translateX: interpolate(progress, [0, 1], [dimensions.width * 0.3, 0]) }] };
    },
  },
  SwipeDown: {
    topScreenStyle: (event, dimensions) => swipeStyle(event, dimensions, 'y'),
    belowTopScreenStyle: (event, dimensions) => {
      const progress = progressOf(event, dimensions, 'y');
      return { transform: [{ translateY: interpolate(progress, [0, 1], [-dimensions.height * 0.3, 0]) }] };
    },
  },
  SwipeUp: {
    topScreenStyle: (event, dimensions) => swipeStyle(event, dimensions, 'y'),
    belowTopScreenStyle: (event, dimensions) => {
      const progress = progressOf(event, dimensions, 'y');
      return { transform: [{ translateY: interpolate(progress, [0, 1], [dimensions.height * 0.3, 0]) }] };
    },
  },
  Horizontal: {
    topScreenStyle: (event, dimensions) =>
      Math.abs(event.translationX) >= Math.abs(event.translationY)
        ? swipeStyle(event, dimensions, 'x')
        : {},
    belowTopScreenStyle: (event, dimensions) => {
      const progress = progressOf(event, dimensions, 'x');
      return { opacity: interpolate(progress, [0, 1], [0.7, 1]) };
    },
  },
  Vertical: {
    topScreenStyle: (event, dimensions) =>
      Math.abs(event.translationY) >= Math.abs(event.translationX)
        ? swipeStyle(event, dimensions, 'y')
        : {},
    belowTopScreenStyle: (event, dimensions) => {
      const progress = progressOf(event, dimensions, 'y');
      return { opacity: interpolate(progress, [0, 1], [0.7, 1]) };
    },
  },
  TwoDimensional: {
    topScreenStyle: (event) => ({
      transform: [{ translateX: event.translationX }, { translateY: event.translationY }],
    }),
    belowTopScreenStyle: (event, dimensions) => {
      const progress = clamp(
        Math.hypot(event.translationX, event.translationY) /
          Math.max(1, Math.hypot(dimensions.width, dimensions.height)),
        0,
        1
      );
      return { opacity: interpolate(progress, [0, 1], [0.7, 1]) };
    },
  },
  SwipeRightFade: {
    topScreenStyle: (event, dimensions) => {
      const progress = progressOf(event, dimensions, 'x');
      return {
        ...swipeStyle(event, dimensions, 'x'),
        opacity: interpolate(progress, [0, 1], [1, 0.3]),
      };
    },
    belowTopScreenStyle: (event, dimensions) => ScreenTransition.SwipeRight.belowTopScreenStyle(event, dimensions),
  },
};

/** Starts a screen transition for `stackTag`. */
export function startScreenTransition(config: ScreenTransitionConfig): void {
  const module = turboModule();
  if (module === null) {
    logger.warnOnce(
      'startScreenTransition() requires react-native-screens with the Reanimated integration.',
      1
    );
    return;
  }
  const result = module.startTransition(config.stackTag);
  config.topScreenId = result.topScreenId;
  config.belowTopScreenId = result.belowTopScreenId;
}

/** Finishes (or cancels) a screen transition. */
export function finishScreenTransition(config: ScreenTransitionConfig): void {
  turboModule()?.finishTransition(config.stackTag, config.isTransitionCanceled);
  config.onFinishAnimation?.();
}
