import type { SettledUpdate } from './commonTypes';
import type { IAnimatedComponentInternal } from './createAnimatedComponent/commonTypes';
export declare function requestSettledPropsSync(): void;
export declare const PropsRegistryGarbageCollector: {
    viewsMap: Map<number, IAnimatedComponentInternal>;
    intervalId: NodeJS.Timeout | null;
    registerView(viewTag: number, component: IAnimatedComponentInternal): void;
    unregisterView(viewTag: number): void;
    startSync(): void;
    isViewRegistered: (viewTag: number) => boolean;
    syncPropsBackToReact(): void;
    registerInterval(): void;
    unregisterInterval(): void;
};
export declare function unprocessSettledUpdate({ props, style, keysLastWrittenByAnimatedStyle, }: Omit<SettledUpdate, 'viewTag'>): void;
