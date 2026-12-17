import type { ImageStyle } from 'react-native';
import type { StyleProps } from '../../../commonTypes';
import type { ValueProcessor } from '../../types';
type ResizeMode = NonNullable<ImageStyle['resizeMode']>;
export declare const ERROR_MESSAGES: {
    unsupportedObjectFit(value: string): string;
};
export declare const processObjectFit: ValueProcessor<string, ResizeMode>;
export declare function unprocessObjectFit(props: StyleProps): void;
export {};
