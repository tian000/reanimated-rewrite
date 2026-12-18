'use strict';

/**
 * Babel plugin for react-native-reanimated.
 *
 * In Reanimated 4 workletization is owned by react-native-worklets, so the
 * Reanimated plugin is the Worklets plugin. It is re-exported rather than
 * duplicated to keep a single implementation of the transform.
 */
module.exports = require('react-native-worklets/plugin');
