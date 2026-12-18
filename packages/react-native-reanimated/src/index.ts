/**
 * react-native-reanimated (clean-room implementation of the 4.8.0 public interface).
 *
 * Value bindings are annotated against the pinned public declarations so the
 * API-surface check is exact; the implementations live in the sibling modules.
 */
import type * as Api from '@bench/reanimated-api';

import * as M_SharedTransition from './SharedTransition';
import * as M_animations from './animations';
import * as M_colors from './colors';
import * as M_commonTypes from './commonTypes';
import * as M_components from './components';
import * as M_configHelper from './configHelper';
import * as M_core from './core';
import * as M_createAnimatedComponent from './createAnimatedComponent';
import * as M_css from './css';
import * as M_easing from './easing';
import * as M_featureFlags from './featureFlags';
import * as M_hooks from './hooks';
import * as M_interpolateColor from './interpolateColor';
import * as M_interpolation from './interpolation';
import * as M_isSharedValue from './isSharedValue';
import * as M_jestUtils from './jestUtils';
import * as M_jsVersion from './jsVersion';
import * as M_layoutAnimations from './layoutAnimations';
import * as M_logger from './logger';
import * as M_mappers from './mappers';
import * as M_mutables from './mutables';
import * as M_platformFunctions from './platformFunctions';
import * as M_propAdapters from './propAdapters';
import * as M_screenTransition from './screenTransition';
import * as M_workletFunctions from './workletFunctions';
import * as M_animatedComponents from './animatedComponents';
import { getPresetBuilder } from './layoutAnimations';

export type * from '@bench/reanimated-api';

/** Reanimated default export: the `Animated` namespace. */
const AnimatedDefault: typeof Api.default =
  M_animatedComponents.Animated as unknown as typeof Api.default;
export default AnimatedDefault;

// --- SharedTransition ---
export const SharedTransition: typeof Api.SharedTransition = M_SharedTransition.SharedTransition as unknown as typeof Api.SharedTransition;
export const SharedTransitionType: typeof Api.SharedTransitionType = M_SharedTransition.SharedTransitionType as unknown as typeof Api.SharedTransitionType;

// --- animations ---
export const withTiming: typeof Api.withTiming = M_animations.withTiming;
export const withSpring: typeof Api.withSpring = M_animations.withSpring;
export const withDecay: typeof Api.withDecay = M_animations.withDecay;
export const withSequence: typeof Api.withSequence = M_animations.withSequence;
export const withDelay: typeof Api.withDelay = M_animations.withDelay;
export const withRepeat: typeof Api.withRepeat = M_animations.withRepeat;
export const withClamp: typeof Api.withClamp = M_animations.withClamp;
export const defineAnimation: typeof Api.defineAnimation = M_animations.defineAnimation as unknown as typeof Api.defineAnimation;
export const cancelAnimation: typeof Api.cancelAnimation = M_animations.cancelAnimation;
export const GentleSpringConfig: typeof Api.GentleSpringConfig = M_animations.GentleSpringConfig;
export const GentleSpringConfigWithDuration: typeof Api.GentleSpringConfigWithDuration = M_animations.GentleSpringConfigWithDuration;
export const Reanimated3DefaultSpringConfig: typeof Api.Reanimated3DefaultSpringConfig = M_animations.Reanimated3DefaultSpringConfig;
export const Reanimated3DefaultSpringConfigWithDuration: typeof Api.Reanimated3DefaultSpringConfigWithDuration = M_animations.Reanimated3DefaultSpringConfigWithDuration;
export const SnappySpringConfig: typeof Api.SnappySpringConfig = M_animations.SnappySpringConfig;
export const SnappySpringConfigWithDuration: typeof Api.SnappySpringConfigWithDuration = M_animations.SnappySpringConfigWithDuration;
export const WigglySpringConfig: typeof Api.WigglySpringConfig = M_animations.WigglySpringConfig;
export const WigglySpringConfigWithDuration: typeof Api.WigglySpringConfigWithDuration = M_animations.WigglySpringConfigWithDuration;

// --- colors ---
export const contrastColor: typeof Api.contrastColor = M_colors.contrastColor;
export const convertToRGBA: typeof Api.convertToRGBA = M_colors.convertToRGBA;
export const isColor: typeof Api.isColor = M_colors.isColor;
export const processColor: typeof Api.processColor = M_colors.processColor as unknown as typeof Api.processColor;
export const DynamicColorIOS: typeof Api.DynamicColorIOS = M_colors.DynamicColorIOS;
export const PlatformColor: typeof Api.PlatformColor = M_colors.PlatformColor;

// --- commonTypes ---
export const ReduceMotion: typeof Api.ReduceMotion = M_commonTypes.ReduceMotion as unknown as typeof Api.ReduceMotion;
export const SensorType: typeof Api.SensorType = M_commonTypes.SensorType as unknown as typeof Api.SensorType;
export const IOSReferenceFrame: typeof Api.IOSReferenceFrame = M_commonTypes.IOSReferenceFrame as unknown as typeof Api.IOSReferenceFrame;
export const InterfaceOrientation: typeof Api.InterfaceOrientation = M_commonTypes.InterfaceOrientation as unknown as typeof Api.InterfaceOrientation;
export const KeyboardState: typeof Api.KeyboardState = M_commonTypes.KeyboardState as unknown as typeof Api.KeyboardState;

// --- components ---
export const LayoutAnimationConfig: typeof Api.LayoutAnimationConfig = M_components.LayoutAnimationConfig as unknown as typeof Api.LayoutAnimationConfig;
export const ReducedMotionConfig: typeof Api.ReducedMotionConfig = M_components.ReducedMotionConfig;
export const SharedTransitionBoundary: typeof Api.SharedTransitionBoundary = M_components.SharedTransitionBoundary as unknown as typeof Api.SharedTransitionBoundary;
export const PerformanceMonitor: typeof Api.PerformanceMonitor = M_components.PerformanceMonitor as unknown as typeof Api.PerformanceMonitor;

// --- configHelper ---
export const configureReanimatedLogger: typeof Api.configureReanimatedLogger = M_configHelper.configureReanimatedLogger;

// --- core ---
export const getViewProp: typeof Api.getViewProp = M_core.getViewProp;
export const isConfigured: typeof Api.isConfigured = M_core.isConfigured;
export const isReanimated3: typeof Api.isReanimated3 = M_core.isReanimated3;

// --- createAnimatedComponent ---
export const createAnimatedComponent: typeof Api.createAnimatedComponent = M_createAnimatedComponent.createAnimatedComponent as unknown as typeof Api.createAnimatedComponent;
export const NativeEventsManager: typeof Api.NativeEventsManager = M_createAnimatedComponent.NativeEventsManager as unknown as typeof Api.NativeEventsManager;

// --- css ---
export const cubicBezier: typeof Api.cubicBezier = M_css.cubicBezier;
export const linear: typeof Api.linear = M_css.linear as unknown as typeof Api.linear;
export const steps: typeof Api.steps = M_css.steps as unknown as typeof Api.steps;
export const css: typeof Api.css = M_css.css;
export const createCSSAnimatedComponent: typeof Api.createCSSAnimatedComponent = M_css.createCSSAnimatedComponent as unknown as typeof Api.createCSSAnimatedComponent;

// --- easing ---
export const Easing: typeof Api.Easing = M_easing.Easing;

// --- featureFlags ---
export const getDynamicFeatureFlag: typeof Api.getDynamicFeatureFlag = M_featureFlags.getDynamicFeatureFlag;
export const getStaticFeatureFlag: typeof Api.getStaticFeatureFlag = M_featureFlags.getStaticFeatureFlag;
export const setDynamicFeatureFlag: typeof Api.setDynamicFeatureFlag = M_featureFlags.setDynamicFeatureFlag;

// --- hooks ---
export const useAnimatedStyle: typeof Api.useAnimatedStyle = M_hooks.useAnimatedStyle as unknown as typeof Api.useAnimatedStyle;
export const useAnimatedProps: typeof Api.useAnimatedProps = M_hooks.useAnimatedProps as unknown as typeof Api.useAnimatedProps;
export const useAnimatedRef: typeof Api.useAnimatedRef = M_hooks.useAnimatedRef as unknown as typeof Api.useAnimatedRef;
export const useAnimatedScrollHandler: typeof Api.useAnimatedScrollHandler = M_hooks.useAnimatedScrollHandler;
export const useAnimatedReaction: typeof Api.useAnimatedReaction = M_hooks.useAnimatedReaction;
export const useFrameCallback: typeof Api.useFrameCallback = M_hooks.useFrameCallback;
export const useAnimatedSensor: typeof Api.useAnimatedSensor = M_hooks.useAnimatedSensor;
export const useAnimatedKeyboard: typeof Api.useAnimatedKeyboard = M_hooks.useAnimatedKeyboard;
export const useScrollOffset: typeof Api.useScrollOffset = M_hooks.useScrollOffset;
export const useComposedEventHandler: typeof Api.useComposedEventHandler = M_hooks.useComposedEventHandler as unknown as typeof Api.useComposedEventHandler;
export const useEvent: typeof Api.useEvent = M_hooks.useEvent as unknown as typeof Api.useEvent;
export const useHandler: typeof Api.useHandler = M_hooks.useHandler;
export const useDerivedValue: typeof Api.useDerivedValue = M_hooks.useDerivedValue;
export const useSharedValue: typeof Api.useSharedValue = M_hooks.useSharedValue;
export const useTimestamp: typeof Api.useTimestamp = M_hooks.useTimestamp;
export const useReducedMotion: typeof Api.useReducedMotion = M_hooks.useReducedMotion;
export const useScrollViewOffset: typeof Api.useScrollViewOffset = M_hooks.useScrollOffset;

// --- interpolateColor ---
export const Extrapolate: typeof Api.Extrapolate = M_interpolateColor.Extrapolate as unknown as typeof Api.Extrapolate;
export const interpolateColor: typeof Api.interpolateColor = M_interpolateColor.interpolateColor;

// --- interpolation ---
export const clamp: typeof Api.clamp = M_interpolation.clamp;
export const Extrapolation: typeof Api.Extrapolation = M_interpolation.Extrapolation as unknown as typeof Api.Extrapolation;
export const interpolate: typeof Api.interpolate = M_interpolation.interpolate;

// --- isSharedValue ---
export const isSharedValue: typeof Api.isSharedValue = M_isSharedValue.isSharedValue;

// --- jestUtils ---
export const advanceAnimationByFrame: typeof Api.advanceAnimationByFrame = M_jestUtils.advanceAnimationByFrame;
export const advanceAnimationByTime: typeof Api.advanceAnimationByTime = M_jestUtils.advanceAnimationByTime;
export const getAnimatedStyle: typeof Api.getAnimatedStyle = M_jestUtils.getAnimatedStyle as unknown as typeof Api.getAnimatedStyle;
export const setUpTests: typeof Api.setUpTests = M_jestUtils.setUpTests;
export const withReanimatedTimer: typeof Api.withReanimatedTimer = M_jestUtils.withReanimatedTimer;

// --- jsVersion ---
export const reanimatedVersion: typeof Api.reanimatedVersion = M_jsVersion.jsVersion as unknown as typeof Api.reanimatedVersion;

// --- layoutAnimations ---
export const BaseAnimationBuilder: typeof Api.BaseAnimationBuilder = M_layoutAnimations.BaseAnimationBuilder;
export const ComplexAnimationBuilder: typeof Api.ComplexAnimationBuilder = M_layoutAnimations.ComplexAnimationBuilder as unknown as typeof Api.ComplexAnimationBuilder;
export const Keyframe: typeof Api.Keyframe = M_layoutAnimations.Keyframe;
export const Layout: typeof Api.Layout = M_layoutAnimations.Layout as unknown as typeof Api.Layout;
export const LinearTransition: typeof Api.LinearTransition = M_layoutAnimations.LinearTransition as unknown as typeof Api.LinearTransition;
export const CurvedTransition: typeof Api.CurvedTransition = M_layoutAnimations.CurvedTransition;
export const FadingTransition: typeof Api.FadingTransition = M_layoutAnimations.FadingTransition;
export const JumpingTransition: typeof Api.JumpingTransition = M_layoutAnimations.JumpingTransition;
export const SequencedTransition: typeof Api.SequencedTransition = M_layoutAnimations.SequencedTransition;
export const EntryExitTransition: typeof Api.EntryExitTransition = M_layoutAnimations.EntryExitTransition;
export const enableLayoutAnimations: typeof Api.enableLayoutAnimations = M_layoutAnimations.enableLayoutAnimations;

// --- logger ---
export const ReanimatedLogLevel: typeof Api.ReanimatedLogLevel = M_logger.ReanimatedLogLevel as unknown as typeof Api.ReanimatedLogLevel;

// --- mappers ---
export const startMapper: typeof Api.startMapper = M_mappers.startMapper;
export const stopMapper: typeof Api.stopMapper = M_mappers.stopMapper;

// --- mutables ---
export const makeMutable: typeof Api.makeMutable = M_mutables.makeMutable;

// --- platformFunctions ---
export const measure: typeof Api.measure = M_platformFunctions.measure;
export const scrollTo: typeof Api.scrollTo = M_platformFunctions.scrollTo;
export const dispatchCommand: typeof Api.dispatchCommand = M_platformFunctions.dispatchCommand;
export const setNativeProps: typeof Api.setNativeProps = M_platformFunctions.setNativeProps;
export const getRelativeCoords: typeof Api.getRelativeCoords = M_platformFunctions.getRelativeCoords;
export const setGestureState: typeof Api.setGestureState = M_platformFunctions.setGestureState;

// --- propAdapters ---
export const createAnimatedPropAdapter: typeof Api.createAnimatedPropAdapter = M_propAdapters.createAnimatedPropAdapter;
export const getUseOfValueInStyleWarning: typeof Api.getUseOfValueInStyleWarning = M_propAdapters.getUseOfValueInStyleWarning;

// --- screenTransition ---
export const finishScreenTransition: typeof Api.finishScreenTransition = M_screenTransition.finishScreenTransition;
export const startScreenTransition: typeof Api.startScreenTransition = M_screenTransition.startScreenTransition;
export const ScreenTransition: typeof Api.ScreenTransition = M_screenTransition.ScreenTransition;

// --- workletFunctions ---
export const createWorkletRuntime: typeof Api.createWorkletRuntime = M_workletFunctions.createWorkletRuntime as unknown as typeof Api.createWorkletRuntime;
export const executeOnUIRuntimeSync: typeof Api.executeOnUIRuntimeSync = M_workletFunctions.executeOnUIRuntimeSync;
export const isWorkletFunction: typeof Api.isWorkletFunction = M_workletFunctions.isWorkletFunction;
export const makeShareableCloneRecursive: typeof Api.makeShareableCloneRecursive = M_workletFunctions.makeShareableCloneRecursive as unknown as typeof Api.makeShareableCloneRecursive;
export const runOnJS: typeof Api.runOnJS = M_workletFunctions.runOnJS as unknown as typeof Api.runOnJS;
export const runOnRuntime: typeof Api.runOnRuntime = M_workletFunctions.runOnRuntime as unknown as typeof Api.runOnRuntime;
export const runOnUI: typeof Api.runOnUI = M_workletFunctions.runOnUI;

// --- entering / exiting presets ---
export const BounceIn: typeof Api.BounceIn = getPresetBuilder('BounceIn') as unknown as typeof Api.BounceIn;
export const BounceInDown: typeof Api.BounceInDown = getPresetBuilder('BounceInDown') as unknown as typeof Api.BounceInDown;
export const BounceInLeft: typeof Api.BounceInLeft = getPresetBuilder('BounceInLeft') as unknown as typeof Api.BounceInLeft;
export const BounceInRight: typeof Api.BounceInRight = getPresetBuilder('BounceInRight') as unknown as typeof Api.BounceInRight;
export const BounceInUp: typeof Api.BounceInUp = getPresetBuilder('BounceInUp') as unknown as typeof Api.BounceInUp;
export const BounceOut: typeof Api.BounceOut = getPresetBuilder('BounceOut') as unknown as typeof Api.BounceOut;
export const BounceOutDown: typeof Api.BounceOutDown = getPresetBuilder('BounceOutDown') as unknown as typeof Api.BounceOutDown;
export const BounceOutLeft: typeof Api.BounceOutLeft = getPresetBuilder('BounceOutLeft') as unknown as typeof Api.BounceOutLeft;
export const BounceOutRight: typeof Api.BounceOutRight = getPresetBuilder('BounceOutRight') as unknown as typeof Api.BounceOutRight;
export const BounceOutUp: typeof Api.BounceOutUp = getPresetBuilder('BounceOutUp') as unknown as typeof Api.BounceOutUp;
export const FadeIn: typeof Api.FadeIn = getPresetBuilder('FadeIn') as unknown as typeof Api.FadeIn;
export const FadeInDown: typeof Api.FadeInDown = getPresetBuilder('FadeInDown') as unknown as typeof Api.FadeInDown;
export const FadeInLeft: typeof Api.FadeInLeft = getPresetBuilder('FadeInLeft') as unknown as typeof Api.FadeInLeft;
export const FadeInRight: typeof Api.FadeInRight = getPresetBuilder('FadeInRight') as unknown as typeof Api.FadeInRight;
export const FadeInUp: typeof Api.FadeInUp = getPresetBuilder('FadeInUp') as unknown as typeof Api.FadeInUp;
export const FadeOut: typeof Api.FadeOut = getPresetBuilder('FadeOut') as unknown as typeof Api.FadeOut;
export const FadeOutDown: typeof Api.FadeOutDown = getPresetBuilder('FadeOutDown') as unknown as typeof Api.FadeOutDown;
export const FadeOutLeft: typeof Api.FadeOutLeft = getPresetBuilder('FadeOutLeft') as unknown as typeof Api.FadeOutLeft;
export const FadeOutRight: typeof Api.FadeOutRight = getPresetBuilder('FadeOutRight') as unknown as typeof Api.FadeOutRight;
export const FadeOutUp: typeof Api.FadeOutUp = getPresetBuilder('FadeOutUp') as unknown as typeof Api.FadeOutUp;
export const FlipInEasyX: typeof Api.FlipInEasyX = getPresetBuilder('FlipInEasyX') as unknown as typeof Api.FlipInEasyX;
export const FlipInEasyY: typeof Api.FlipInEasyY = getPresetBuilder('FlipInEasyY') as unknown as typeof Api.FlipInEasyY;
export const FlipInXDown: typeof Api.FlipInXDown = getPresetBuilder('FlipInXDown') as unknown as typeof Api.FlipInXDown;
export const FlipInXUp: typeof Api.FlipInXUp = getPresetBuilder('FlipInXUp') as unknown as typeof Api.FlipInXUp;
export const FlipInYLeft: typeof Api.FlipInYLeft = getPresetBuilder('FlipInYLeft') as unknown as typeof Api.FlipInYLeft;
export const FlipInYRight: typeof Api.FlipInYRight = getPresetBuilder('FlipInYRight') as unknown as typeof Api.FlipInYRight;
export const FlipOutEasyX: typeof Api.FlipOutEasyX = getPresetBuilder('FlipOutEasyX') as unknown as typeof Api.FlipOutEasyX;
export const FlipOutEasyY: typeof Api.FlipOutEasyY = getPresetBuilder('FlipOutEasyY') as unknown as typeof Api.FlipOutEasyY;
export const FlipOutXDown: typeof Api.FlipOutXDown = getPresetBuilder('FlipOutXDown') as unknown as typeof Api.FlipOutXDown;
export const FlipOutXUp: typeof Api.FlipOutXUp = getPresetBuilder('FlipOutXUp') as unknown as typeof Api.FlipOutXUp;
export const FlipOutYLeft: typeof Api.FlipOutYLeft = getPresetBuilder('FlipOutYLeft') as unknown as typeof Api.FlipOutYLeft;
export const FlipOutYRight: typeof Api.FlipOutYRight = getPresetBuilder('FlipOutYRight') as unknown as typeof Api.FlipOutYRight;
export const LightSpeedInLeft: typeof Api.LightSpeedInLeft = getPresetBuilder('LightSpeedInLeft') as unknown as typeof Api.LightSpeedInLeft;
export const LightSpeedInRight: typeof Api.LightSpeedInRight = getPresetBuilder('LightSpeedInRight') as unknown as typeof Api.LightSpeedInRight;
export const LightSpeedOutLeft: typeof Api.LightSpeedOutLeft = getPresetBuilder('LightSpeedOutLeft') as unknown as typeof Api.LightSpeedOutLeft;
export const LightSpeedOutRight: typeof Api.LightSpeedOutRight = getPresetBuilder('LightSpeedOutRight') as unknown as typeof Api.LightSpeedOutRight;
export const PinwheelIn: typeof Api.PinwheelIn = getPresetBuilder('PinwheelIn') as unknown as typeof Api.PinwheelIn;
export const PinwheelOut: typeof Api.PinwheelOut = getPresetBuilder('PinwheelOut') as unknown as typeof Api.PinwheelOut;
export const RollInLeft: typeof Api.RollInLeft = getPresetBuilder('RollInLeft') as unknown as typeof Api.RollInLeft;
export const RollInRight: typeof Api.RollInRight = getPresetBuilder('RollInRight') as unknown as typeof Api.RollInRight;
export const RollOutLeft: typeof Api.RollOutLeft = getPresetBuilder('RollOutLeft') as unknown as typeof Api.RollOutLeft;
export const RollOutRight: typeof Api.RollOutRight = getPresetBuilder('RollOutRight') as unknown as typeof Api.RollOutRight;
export const RotateInDownLeft: typeof Api.RotateInDownLeft = getPresetBuilder('RotateInDownLeft') as unknown as typeof Api.RotateInDownLeft;
export const RotateInDownRight: typeof Api.RotateInDownRight = getPresetBuilder('RotateInDownRight') as unknown as typeof Api.RotateInDownRight;
export const RotateInUpLeft: typeof Api.RotateInUpLeft = getPresetBuilder('RotateInUpLeft') as unknown as typeof Api.RotateInUpLeft;
export const RotateInUpRight: typeof Api.RotateInUpRight = getPresetBuilder('RotateInUpRight') as unknown as typeof Api.RotateInUpRight;
export const RotateOutDownLeft: typeof Api.RotateOutDownLeft = getPresetBuilder('RotateOutDownLeft') as unknown as typeof Api.RotateOutDownLeft;
export const RotateOutDownRight: typeof Api.RotateOutDownRight = getPresetBuilder('RotateOutDownRight') as unknown as typeof Api.RotateOutDownRight;
export const RotateOutUpLeft: typeof Api.RotateOutUpLeft = getPresetBuilder('RotateOutUpLeft') as unknown as typeof Api.RotateOutUpLeft;
export const RotateOutUpRight: typeof Api.RotateOutUpRight = getPresetBuilder('RotateOutUpRight') as unknown as typeof Api.RotateOutUpRight;
export const SlideInDown: typeof Api.SlideInDown = getPresetBuilder('SlideInDown') as unknown as typeof Api.SlideInDown;
export const SlideInLeft: typeof Api.SlideInLeft = getPresetBuilder('SlideInLeft') as unknown as typeof Api.SlideInLeft;
export const SlideInRight: typeof Api.SlideInRight = getPresetBuilder('SlideInRight') as unknown as typeof Api.SlideInRight;
export const SlideInUp: typeof Api.SlideInUp = getPresetBuilder('SlideInUp') as unknown as typeof Api.SlideInUp;
export const SlideOutDown: typeof Api.SlideOutDown = getPresetBuilder('SlideOutDown') as unknown as typeof Api.SlideOutDown;
export const SlideOutLeft: typeof Api.SlideOutLeft = getPresetBuilder('SlideOutLeft') as unknown as typeof Api.SlideOutLeft;
export const SlideOutRight: typeof Api.SlideOutRight = getPresetBuilder('SlideOutRight') as unknown as typeof Api.SlideOutRight;
export const SlideOutUp: typeof Api.SlideOutUp = getPresetBuilder('SlideOutUp') as unknown as typeof Api.SlideOutUp;
export const StretchInX: typeof Api.StretchInX = getPresetBuilder('StretchInX') as unknown as typeof Api.StretchInX;
export const StretchInY: typeof Api.StretchInY = getPresetBuilder('StretchInY') as unknown as typeof Api.StretchInY;
export const StretchOutX: typeof Api.StretchOutX = getPresetBuilder('StretchOutX') as unknown as typeof Api.StretchOutX;
export const StretchOutY: typeof Api.StretchOutY = getPresetBuilder('StretchOutY') as unknown as typeof Api.StretchOutY;
export const ZoomIn: typeof Api.ZoomIn = getPresetBuilder('ZoomIn') as unknown as typeof Api.ZoomIn;
export const ZoomInDown: typeof Api.ZoomInDown = getPresetBuilder('ZoomInDown') as unknown as typeof Api.ZoomInDown;
export const ZoomInEasyDown: typeof Api.ZoomInEasyDown = getPresetBuilder('ZoomInEasyDown') as unknown as typeof Api.ZoomInEasyDown;
export const ZoomInEasyUp: typeof Api.ZoomInEasyUp = getPresetBuilder('ZoomInEasyUp') as unknown as typeof Api.ZoomInEasyUp;
export const ZoomInLeft: typeof Api.ZoomInLeft = getPresetBuilder('ZoomInLeft') as unknown as typeof Api.ZoomInLeft;
export const ZoomInRight: typeof Api.ZoomInRight = getPresetBuilder('ZoomInRight') as unknown as typeof Api.ZoomInRight;
export const ZoomInRotate: typeof Api.ZoomInRotate = getPresetBuilder('ZoomInRotate') as unknown as typeof Api.ZoomInRotate;
export const ZoomInUp: typeof Api.ZoomInUp = getPresetBuilder('ZoomInUp') as unknown as typeof Api.ZoomInUp;
export const ZoomOut: typeof Api.ZoomOut = getPresetBuilder('ZoomOut') as unknown as typeof Api.ZoomOut;
export const ZoomOutDown: typeof Api.ZoomOutDown = getPresetBuilder('ZoomOutDown') as unknown as typeof Api.ZoomOutDown;
export const ZoomOutEasyDown: typeof Api.ZoomOutEasyDown = getPresetBuilder('ZoomOutEasyDown') as unknown as typeof Api.ZoomOutEasyDown;
export const ZoomOutEasyUp: typeof Api.ZoomOutEasyUp = getPresetBuilder('ZoomOutEasyUp') as unknown as typeof Api.ZoomOutEasyUp;
export const ZoomOutLeft: typeof Api.ZoomOutLeft = getPresetBuilder('ZoomOutLeft') as unknown as typeof Api.ZoomOutLeft;
export const ZoomOutRight: typeof Api.ZoomOutRight = getPresetBuilder('ZoomOutRight') as unknown as typeof Api.ZoomOutRight;
export const ZoomOutRotate: typeof Api.ZoomOutRotate = getPresetBuilder('ZoomOutRotate') as unknown as typeof Api.ZoomOutRotate;
export const ZoomOutUp: typeof Api.ZoomOutUp = getPresetBuilder('ZoomOutUp') as unknown as typeof Api.ZoomOutUp;
