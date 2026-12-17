import type { LayoutAnimationFunction, LayoutAnimationType } from './commonTypes';
import type { ReanimatedKeyframe } from './layoutReanimation/animationBuilder/Keyframe';
import type { ProgressSharedTransitionAnimation, SharedTransitionContentFade } from './layoutReanimation/SharedTransition';
export declare const updateLayoutAnimations: (viewTag: number, type: LayoutAnimationType, config?: ReanimatedKeyframe | LayoutAnimationFunction | ProgressSharedTransitionAnimation, isUnmounting?: boolean, sharedTransitionTag?: string, sharedTransitionContentFade?: SharedTransitionContentFade, sharedTransitionCallback?: (finished: boolean) => void, sharedTransitionFollowsTarget?: boolean) => void;
