import type { TextStyle, ViewStyle } from 'react-native';
import type { RuleBuilder } from '../types';
type BoxShadowProps = Pick<ViewStyle, 'shadowColor' | 'shadowOffset' | 'shadowOpacity' | 'shadowRadius'>;
export declare const boxShadowBuilder: RuleBuilder<BoxShadowProps>;
type TextShadowProps = Pick<TextStyle, 'textShadowColor' | 'textShadowOffset' | 'textShadowRadius'>;
export declare const textShadowBuilder: RuleBuilder<TextShadowProps>;
export {};
