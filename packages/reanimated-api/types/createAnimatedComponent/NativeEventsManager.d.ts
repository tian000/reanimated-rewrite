import type { AnimatedComponentRef, INativeEventsManager, InitialComponentProps, ManagedAnimatedComponent } from './commonTypes';
export declare class NativeEventsManager implements INativeEventsManager {
    #private;
    constructor(component: ManagedAnimatedComponent, options?: ComponentOptions);
    attachEvents(): void;
    detachEvents(): void;
    updateEvents(prevProps?: Readonly<import("./commonTypes").AnimatedComponentProps<InitialComponentProps>>): void;
    private getEventViewTag;
}
type ComponentOptions = {
    setNativeProps?: (ref: AnimatedComponentRef, props: InitialComponentProps) => void;
};
export {};
