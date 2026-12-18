/**
 * Logger configuration entry point.
 */
import type { LogFunction, LoggerConfig } from './logger';
import { getLoggerConfig, updateLoggerConfig } from './logger';

/** Applies a logger configuration; later calls replace earlier ones. */
export function configureReanimatedLogger(config: LoggerConfig, onLog?: LogFunction): void {
  updateLoggerConfig(getLoggerConfig(), config, onLog);
}
