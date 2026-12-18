import type { TurboModule } from 'react-native';
import { TurboModuleRegistry } from 'react-native';

export interface Spec extends TurboModule {
  installTurboModule(bundleModeEnabled: boolean): boolean;
  toggleSlowAnimationsOnUIRuntime(): boolean;
}

export default TurboModuleRegistry.get<Spec>('WorkletsModule');
