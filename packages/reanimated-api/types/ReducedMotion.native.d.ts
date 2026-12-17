export declare function isReducedMotionEnabledInSystem(): boolean;
export declare const ReducedMotionManager: {
    jsValue: boolean;
    uiValue: import("./commonTypes").Mutable<boolean>;
    listeners: Set<() => void>;
    setEnabled(value: boolean): void;
};
