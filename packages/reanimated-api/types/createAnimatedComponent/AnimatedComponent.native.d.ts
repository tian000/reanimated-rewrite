import type React from 'react';
import type { StyleProps } from '../commonTypes';
import { LayoutAnimationType } from '../commonTypes';
import { SkipEnteringContext } from '../component/LayoutAnimationConfig';
import ReanimatedAnimatedComponent from '../css/component/AnimatedComponent';
import { SharedTransition } from '../layoutReanimation/SharedTransition';
import type { AnimatedComponentProps, AnimatedComponentRef, AnimatedProps, AnyComponent, IAnimatedComponentInternal, INativeEventsManager, InitialComponentProps, LayoutAnimationOrBuilder, NestedArray, ViewInfo } from './commonTypes';
import { InlinePropManager } from './InlinePropManager';
import { PropsFilter } from './PropsFilter';
export type Options<P> = {
    setNativeProps?: (ref: AnimatedComponentRef, props: P) => void;
    jsProps?: string[];
};
export default class AnimatedComponent extends ReanimatedAnimatedComponent<AnimatedComponentProps<InitialComponentProps>, {
    settledProps?: StyleProps;
    settledStyle?: StyleProps;
}> implements IAnimatedComponentInternal {
    _options?: Options<InitialComponentProps>;
    _displayName: string;
    _animatedStyles: StyleProps[];
    _prevAnimatedStyles: StyleProps[];
    _animatedProps: Partial<AnimatedComponentProps<AnimatedProps>>[];
    _prevAnimatedProps: Partial<AnimatedComponentProps<AnimatedProps>>[];
    _isFirstRender: boolean;
    jestInlineStyle: NestedArray<StyleProps> | undefined;
    jestAnimatedStyle: {
        value: StyleProps;
    };
    jestAnimatedProps: {
        value: AnimatedProps;
    };
    _InlinePropManager: InlinePropManager;
    _PropsFilter: PropsFilter;
    _NativeEventsManager?: INativeEventsManager;
    _hasWarnedAboutLayoutAnimationStyleOverwriting?: boolean;
    static contextType: React.Context<React.RefObject<boolean> | null>;
    context: React.ContextType<typeof SkipEnteringContext>;
    reanimatedID: number;
    _sharedTransition?: SharedTransition;
    _defaultSharedTransition?: SharedTransition;
    _sharedTransitionTag?: string;
    _sharedTransitionFadeContent?: SharedTransition['fadeContentV'];
    constructor(ChildComponent: AnyComponent, props: AnimatedComponentProps<InitialComponentProps>, displayName: string, options?: Options<InitialComponentProps>, context?: React.ContextType<typeof SkipEnteringContext>);
    componentDidMount(): void;
    componentWillUnmount(): void;
    _syncStylePropsBackToReact(props: StyleProps, style: StyleProps): void;
    _detachHostBindings(previousViewInfo: ViewInfo): void;
    _attachHostBindings(): void;
    _detachStyles(viewTag?: number): void;
    setNativeProps(props: StyleProps): void;
    _handleAnimatedStylesUpdate(prevStyles: StyleProps[], currentStyles: StyleProps[], jestAnimatedStyleOrProps: {
        value: StyleProps;
    }): void;
    _updateAnimatedStylesAndProps(): void;
    componentDidUpdate(): void;
    _updateStyles(props: AnimatedComponentProps<InitialComponentProps>): void;
    _configureEnteringAnimation(context?: React.RefObject<boolean> | null): void;
    _configureLayoutAnimation(type: LayoutAnimationType, currentConfig: LayoutAnimationOrBuilder | undefined, previousConfig?: LayoutAnimationOrBuilder): void;
    _onReducedMotionChange: () => void;
    _syncReducedMotionListener(): void;
    _configureSharedTransition(useNativeId?: boolean): void;
    getSnapshotBeforeUpdate(prevProps: AnimatedComponentProps<InitialComponentProps>): null;
    render(): React.JSX.Element;
}
