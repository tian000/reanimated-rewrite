import type { FilterFunction } from 'react-native';
import type { FilterArray, ValueProcessor } from '../../types';
export declare const ERROR_MESSAGES: {
    invalidFilter(value: unknown): string;
};
export declare const processFilter: ValueProcessor<ReadonlyArray<FilterFunction> | string, FilterArray>;
