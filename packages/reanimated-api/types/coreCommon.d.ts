import type { InternalHostInstance, LayoutAnimationBatchItem, SensorConfig, SensorType, SensorValueMap, SharedValue } from './commonTypes';
import { SensorContainer } from './SensorContainer';
export { startMapper, stopMapper } from './mappers';
export { makeMutable } from './mutables';
export declare const EDGE_TO_EDGE: boolean;
/**
 * @deprecated Please use the exported variable `reanimatedVersion` instead.
 * @returns `false` in Reanimated 4, `true` in Reanimated 3, doesn't exist in
 *   Reanimated 2 or 1
 */
export declare const isReanimated3: () => boolean;
/**
 * @deprecated Please use the exported variable `reanimatedVersion` instead.
 * @returns `false` in Reanimated 4, `true` in Reanimated 3, doesn't exist in
 *   Reanimated 2 or 1
 */
export declare const isConfigured: () => boolean;
export declare function getViewProp<T>(viewTag: number, propName: string, component?: InternalHostInstance | null): Promise<T>;
export declare function getSensorContainer(): SensorContainer;
export declare function createEventHandlerWorklet<TEvent>(eventHandler: (event: TEvent) => void): (_eventTimestamp: number, event: TEvent) => void;
export declare function unregisterEventHandler(id: number): void;
export declare function createKeyboardEventHandlerWorklet(eventHandler: (state: number, height: number) => void): (state: number, height: number) => void;
export declare function unsubscribeFromKeyboardEvents(listenerId: number): void;
export declare function isSensorAvailable(sensorType: SensorType): boolean;
export declare function initializeSensor<T extends SensorType>(sensorType: T, config: SensorConfig): SharedValue<SensorValueMap[T]>;
export declare function unregisterSensor(sensorId: number): void;
/**
 * @deprecated This function no longer has any effect in Reanimated and will be
 *   removed in the future.
 */
export declare function enableLayoutAnimations(_flag: boolean, _isCallByUser?: boolean): void;
export declare function configureLayoutAnimationBatch(layoutAnimationsBatch: LayoutAnimationBatchItem[]): void;
export declare function setShouldAnimateExitingForTag(viewTag: number | HTMLElement, shouldAnimate: boolean): void;
