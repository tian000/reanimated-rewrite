import type { FrameInfo } from './commonTypes';
export default class FrameCallbackRegistryJS {
    private nextCallbackId;
    private nextCallId;
    private previousFrameTimestamp;
    private frameCallbackRegistry;
    private activeFrameCallbacks;
    registerFrameCallback(callback: (frameInfo: FrameInfo) => void): number;
    unregisterFrameCallback(callbackId: number): void;
    manageStateFrameCallback(callbackId: number, state: boolean): void;
    private runCallbacks;
}
