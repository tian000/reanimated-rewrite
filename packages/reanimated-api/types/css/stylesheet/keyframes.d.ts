import type { CSSAnimationKeyframes, CSSKeyframesRule } from '../types';
export default function keyframes<S extends object>(keyframeDefinitions: CSSAnimationKeyframes<S>): CSSKeyframesRule;
