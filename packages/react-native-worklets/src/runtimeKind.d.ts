/**
 * Hand-written declaration for `runtimeKind.js`.
 *
 * The enum is re-exported from `@bench/worklets-api/enums` so that value and
 * type positions agree with the published `react-native-worklets` declarations.
 */
import { RuntimeKind } from '@bench/worklets-api/enums';

export { RuntimeKind };

/** The kind of runtime the caller runs on. */
export declare function getRuntimeKind(): RuntimeKind;

/** Whether the caller runs on the React Native Runtime. */
export declare function isRNRuntime(): boolean;

/** Whether the caller runs on the UI Runtime. */
export declare function isUIRuntime(): boolean;

/** Whether the caller runs on a Worker Runtime. */
export declare function isWorkerRuntime(): boolean;

/** Whether the caller runs on any Worklet Runtime (UI or Worker). */
export declare function isWorkletRuntime(): boolean;
