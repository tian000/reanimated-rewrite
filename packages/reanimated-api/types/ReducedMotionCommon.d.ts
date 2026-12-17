export declare function createReducedMotionManager(initialValue: boolean): {
    jsValue: boolean;
    uiValue: import("./commonTypes").Mutable<boolean>;
    listeners: Set<() => void>;
    setEnabled(value: boolean): void;
};
