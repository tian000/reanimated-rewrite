import type { FrameInfo } from './commonTypes';
export default class FrameCallbackRegistryJS {
    private nextCallbackId;
    constructor();
    registerFrameCallback(callback: (frameInfo: FrameInfo) => void): number;
    unregisterFrameCallback(callbackId: number): void;
    manageStateFrameCallback(callbackId: number, state: boolean): void;
}
