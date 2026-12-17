import type { AnimatedKeyboardOptions, SensorConfig, SensorType, SensorValueMap } from './commonTypes';
export { configureLayoutAnimationBatch, enableLayoutAnimations, getViewProp, initializeSensor, isConfigured, isReanimated3, isSensorAvailable, makeMutable, setShouldAnimateExitingForTag, startMapper, stopMapper, unregisterEventHandler, unregisterSensor, unsubscribeFromKeyboardEvents, } from './coreCommon';
export declare function registerEventHandler<TEvent>(eventHandler: (event: TEvent) => void, eventName: string, emitterReactTag?: number): number;
export declare function subscribeForKeyboardEvents(eventHandler: (state: number, height: number) => void, options: AnimatedKeyboardOptions): number;
export declare function registerSensor<T extends SensorType>(sensorType: T, config: SensorConfig, eventHandler: (data: SensorValueMap[T], orientationDegrees: number) => void): number;
