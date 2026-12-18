/**
 * `react-native-reanimated/mock`
 *
 * Jest setups historically replaced the whole module with this file. The JS
 * runtime already behaves deterministically under fake timers, so the mock
 * re-exports the implementation and adds the `__esModule` interop marker.
 */
import Animated from './index';

export * from './index';
export default Animated;
