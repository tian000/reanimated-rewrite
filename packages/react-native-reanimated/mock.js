'use strict';

/**
 * `react-native-reanimated/mock`
 *
 * The JavaScript runtime is a full implementation, so the mock is simply the
 * implementation itself: tests get deterministic behaviour instead of stubs.
 */
const mock = require('./src/mock');
const rn = require('react-native');
module.exports = {
  ...mock,
  Svg: rn.View,
  Circle: rn.View,
};
