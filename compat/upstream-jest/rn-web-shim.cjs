'use strict';

const React = require('react');

function flattenStyle(style) {
  if (!style) return undefined;
  if (!Array.isArray(style)) return style;
  const out = {};
  for (const entry of style) {
    const flat = flattenStyle(entry);
    if (flat && typeof flat === 'object') Object.assign(out, flat);
  }
  return out;
}

const View = React.forwardRef(function View(props, ref) {
  const {
    testID,
    style,
    collapsable,
    jestAnimatedProps,
    jestAnimatedStyle,
    jestInlineStyle,
    ...rest
  } = props;
  void collapsable;
  void jestAnimatedProps;
  void jestAnimatedStyle;
  void jestInlineStyle;
  return React.createElement('div', {
    ...rest,
    ref,
    'data-testid': testID,
    style: flattenStyle(style),
  });
});

const Text = React.forwardRef(function Text(props, ref) {
  const { testID, style, ...rest } = props;
  return React.createElement('span', {
    ...rest,
    ref,
    'data-testid': testID,
    style: flattenStyle(style),
  });
});

const Button = React.forwardRef(function Button(props, ref) {
  const { title, onPress, testID, ...rest } = props;
  return React.createElement(
    'button',
    { ...rest, ref, type: 'button', 'data-testid': testID, onClick: onPress },
    title
  );
});

const Image = React.forwardRef(function Image(props, ref) {
  const { testID, style, ...rest } = props;
  return React.createElement('img', {
    ...rest,
    ref,
    'data-testid': testID,
    style: flattenStyle(style),
  });
});

const ScrollView = View;
const FlatList = View;
const Pressable = Button;

module.exports = {
  View,
  Text,
  Button,
  Image,
  ScrollView,
  FlatList,
  Pressable,
  Platform: { OS: 'web', select: (obj) => obj.web ?? obj.default },
  StyleSheet: {
    create: (styles) => styles,
    flatten: flattenStyle,
  },
  findNodeHandle: () => null,
};
