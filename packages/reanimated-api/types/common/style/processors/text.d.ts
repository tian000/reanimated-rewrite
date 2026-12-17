import type { TextStyle } from 'react-native';
import type { StyleProps } from '../../../commonTypes';
import type { ValueProcessor } from '../../types';
type TextAlignVertical = NonNullable<TextStyle['textAlignVertical']>;
export declare const ERROR_MESSAGES: {
    unsupportedVerticalAlign(value: string): string;
};
export declare const processVerticalAlign: ValueProcessor<string, TextAlignVertical>;
export declare function unprocessVerticalAlign(props: StyleProps): void;
export {};
