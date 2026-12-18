import assert from 'node:assert/strict';
import { test } from 'node:test';

import {
  BaseAnimationBuilder,
  ComplexAnimationBuilder,
  Keyframe,
  LinearTransition,
  CurvedTransition,
  FadingTransition,
  JumpingTransition,
  SequencedTransition,
  EntryExitTransition,
  maybeBuild,
  processKeyframes,
  getPresetBuilder,
  enableLayoutAnimations,
  areLayoutAnimationsEnabled,
  configureLayoutAnimationBatch,
  getLayoutAnimationBatch,
  setShouldAnimateExitingForTag,
} from '../src/layoutAnimations.ts';
import { LayoutAnimationType, ReduceMotion } from '../src/commonTypes.ts';
import { SharedTransition } from '../src/SharedTransition.ts';

const ENTRY_VALUES = {
  targetOriginX: 10,
  targetOriginY: 20,
  targetWidth: 30,
  targetHeight: 40,
  windowWidth: 400,
  windowHeight: 800,
  currentOriginX: 1,
  currentOriginY: 2,
  currentWidth: 3,
  currentHeight: 4,
  currentBorderRadius: 0,
  targetBorderRadius: 0,
} as never;

test('builders are chainable and expose their configuration', () => {
  const builder = BaseAnimationBuilder.createInstance()
    .duration(500)
    .delay(50)
    .reduceMotion(ReduceMotion.Never)
    .withCallback(() => undefined);

  assert.ok(builder instanceof BaseAnimationBuilder);
  assert.equal(builder.getDuration(), 500);
  assert.equal(builder.getDelay(), 50);
  assert.equal(builder.getReduceMotion(), ReduceMotion.Never);

  const springy = ComplexAnimationBuilder.createInstance().springify().damping(20);
  const [animation, config] = springy.getAnimationAndConfig();
  assert.equal(typeof animation, 'function');
  assert.equal(config.damping, 20);
  assert.equal(config.stiffness, 100);
});

test('static builder helpers create fresh instances', () => {
  const a = (LinearTransition as unknown as typeof BaseAnimationBuilder).duration(100);
  const b = (LinearTransition as unknown as typeof BaseAnimationBuilder).duration(200);
  assert.equal(a.getDuration(), 100);
  assert.equal(b.getDuration(), 200);
  assert.notEqual(a, b);
});

test('linear transition interpolates every layout property', () => {
  const layout = LinearTransition.createInstance().duration(300).build()(ENTRY_VALUES);
  assert.deepEqual(Object.keys(layout.animations).sort(), [
    'height',
    'originX',
    'originY',
    'width',
  ]);
  assert.deepEqual(layout.initialValues, {
    originX: 1,
    originY: 2,
    width: 3,
    height: 4,
  });
  for (const animation of Object.values(layout.animations)) {
    assert.equal(typeof (animation as { onFrame: unknown }).onFrame, 'function');
  }
});

test('curved, fading, jumping and sequenced transitions build', () => {
  for (const builder of [
    CurvedTransition.createInstance(),
    FadingTransition.createInstance(),
    JumpingTransition.createInstance(),
    SequencedTransition.createInstance().reverse(),
    EntryExitTransition.entering(BaseAnimationBuilder.createInstance()),
  ]) {
    const layout = builder.build()(ENTRY_VALUES);
    assert.ok(Object.keys(layout.animations).length > 0);
  }
});

test('entering presets produce initial values and animations', () => {
  const FadeIn = getPresetBuilder('FadeIn');
  assert.ok(FadeIn !== null);
  const layout = FadeIn.createInstance().duration(200).build()(ENTRY_VALUES);
  assert.deepEqual(layout.initialValues, { opacity: 0 });
  assert.equal(typeof (layout.animations.opacity as { onFrame: unknown }).onFrame, 'function');

  const SlideInDown = getPresetBuilder('SlideInDown');
  const slide = SlideInDown?.createInstance().build()(ENTRY_VALUES);
  assert.deepEqual(slide?.initialValues, { originY: 800 });
});

test('every published preset resolves', () => {
  const names = [
    'FadeIn',
    'FadeOut',
    'SlideInLeft',
    'SlideOutRight',
    'ZoomIn',
    'ZoomOut',
    'BounceIn',
    'BounceOut',
    'FlipInXUp',
    'FlipOutYRight',
    'PinwheelIn',
    'RollOutLeft',
    'RotateInDownLeft',
    'RotateOutUpRight',
    'StretchInX',
    'StretchOutY',
    'LightSpeedInLeft',
    'LightSpeedOutRight',
  ];
  for (const name of names) {
    const builder = getPresetBuilder(name);
    assert.ok(builder !== null, `missing preset ${name}`);
    const layout = builder.createInstance().build()(ENTRY_VALUES);
    assert.ok(Object.keys(layout.animations).length > 0, `${name} produced no animations`);
  }
});

test('keyframes are sorted, completed and animated per property', () => {
  const processed = processKeyframes({
    from: { opacity: 0 },
    50: { opacity: 0.5, easing: (t: number) => t },
    to: { opacity: 1 },
  } as never);
  assert.deepEqual(
    processed.map((keyframe) => keyframe.offset),
    [0, 50, 100]
  );

  const layout = new Keyframe({ from: { opacity: 0 }, to: { opacity: 1 } })
    .duration(200)
    .build()(ENTRY_VALUES);
  assert.deepEqual(layout.initialValues, { opacity: 0 });
  assert.equal(typeof (layout.animations.opacity as { onFrame: unknown }).onFrame, 'function');
});

test('keyframes keep non numeric properties as their final value', () => {
  const layout = new Keyframe({
    from: { backgroundColor: 'red' },
    to: { backgroundColor: 'blue' },
  }).build()(ENTRY_VALUES);
  assert.equal(layout.animations.backgroundColor, 'blue');
});

test('maybeBuild converts builders and passes functions through', () => {
  const built = maybeBuild(LinearTransition.createInstance());
  assert.equal(typeof built, 'function');
  const passthrough = (): void => undefined;
  assert.equal(maybeBuild(passthrough), passthrough);
  assert.equal(maybeBuild(undefined), undefined);
  const keyframe = new Keyframe({ from: { opacity: 0 } } as never);
  assert.equal(maybeBuild(keyframe), keyframe);
});

test('layout animation registration is recorded', () => {
  configureLayoutAnimationBatch([]);
  assert.deepEqual(getLayoutAnimationBatch(), []);
  const item = { viewTag: 1, type: LayoutAnimationType.ENTERING, config: undefined };
  configureLayoutAnimationBatch([item]);
  assert.deepEqual(getLayoutAnimationBatch(), [item]);
  enableLayoutAnimations(false);
  assert.equal(areLayoutAnimationsEnabled(), false);
  enableLayoutAnimations(true);
  assert.equal(areLayoutAnimationsEnabled(), true);
  // A tag-less view is ignored rather than throwing.
  setShouldAnimateExitingForTag(-1, true);
});

test('shared transitions build, follow targets and expose progress', () => {
  const transition = SharedTransition.createInstance().duration(250);
  const layout = transition.build()(ENTRY_VALUES);
  assert.ok(Object.keys(layout.animations).length > 0);
  assert.equal(transition.followsTarget(), false);

  const progress = SharedTransition.progressAnimation((values, value) => ({ values, value } as never));
  assert.equal(progress.followsTarget(), true);
  const factory = progress.getProgressAnimation();
  assert.deepEqual(factory({ windowWidth: 1, windowHeight: 1 }, 0.5), {
    values: { windowWidth: 1, windowHeight: 1 },
    value: 0.5,
  });

  const fade = SharedTransition.createInstance().fadeContent({ fadeOut: { end: 0.5 } });
  const contentFade = fade.buildContentFade();
  assert.equal(contentFade?.fadeOutEnd, 0.5);
  assert.equal(typeof contentFade?.fadeIn, 'function');
});

test('BaseAnimationBuilder base build produces a layout animation', () => {
  const layout = BaseAnimationBuilder.createInstance().build()(ENTRY_VALUES);
  assert.equal(typeof (layout.animations.opacity as { onFrame: unknown }).onFrame, 'function');
});
