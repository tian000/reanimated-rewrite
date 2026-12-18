/**
 * Reanimated's logger.
 *
 * Messages are filtered by level and by the `strict` opt-in: a message flagged
 * `{ strict: true }` is emitted only when the user turned strict logging on with
 * `configureReanimatedLogger({ strict: true })`.
 */

export enum ReanimatedLogLevel {
  warn = 1,
  error = 2,
}

export type LogData = {
  level: ReanimatedLogLevel;
  message: string;
};

export type LogFunction = (data: LogData) => void;

export type LoggerConfig = {
  level?: ReanimatedLogLevel;
  strict?: boolean;
};

export type LoggerConfigInternal = {
  logFunction: LogFunction;
  onLog?: LogFunction;
} & Required<LoggerConfig>;

const defaultLogFunction: LogFunction = ({ level, message }) => {
  if (level === ReanimatedLogLevel.error) {
    console.error(message);
    return;
  }
  console.warn(message);
};

const loggerConfig: LoggerConfigInternal = {
  level: ReanimatedLogLevel.warn,
  strict: false,
  logFunction: defaultLogFunction,
};

/** Current logger configuration. Mutated by `updateLoggerConfig`. */
export function getLoggerConfig(): LoggerConfigInternal {
  return loggerConfig;
}

/** Applies a partial configuration, keeping the existing values by default. */
export function updateLoggerConfig(
  currentConfig: LoggerConfigInternal,
  options?: Partial<LoggerConfig>,
  onLog?: LogFunction
): void {
  currentConfig.level = options?.level ?? currentConfig.level;
  currentConfig.strict = options?.strict ?? currentConfig.strict;
  currentConfig.onLog = onLog;
}

function shouldLog(level: ReanimatedLogLevel, options?: LogOptions): boolean {
  if (level < loggerConfig.level) {
    return false;
  }
  if (options?.strict === true && !loggerConfig.strict) {
    return false;
  }
  return true;
}

function emit(level: ReanimatedLogLevel, message: string, options?: LogOptions): void {
  if (!shouldLog(level, options)) {
    return;
  }
  const data: LogData = { level, message };
  loggerConfig.logFunction(data);
  loggerConfig.onLog?.(data);
}

export type LogOptions = {
  strict?: boolean;
};

const warnedMessages = new Set<string>();

export const logger = {
  warn(message: string, options?: LogOptions): void {
    emit(ReanimatedLogLevel.warn, message, options);
  },
  /** Emits `message` at most once per `message`/`level` pair. */
  warnOnce(message: string, level: number): void {
    const key = `${level}:${message}`;
    if (warnedMessages.has(key)) {
      return;
    }
    warnedMessages.add(key);
    emit(level === ReanimatedLogLevel.error ? ReanimatedLogLevel.error : ReanimatedLogLevel.warn, message);
  },
  error(message: string, options?: LogOptions): void {
    emit(ReanimatedLogLevel.error, message, options);
  },
};

/** Clears the `warnOnce` cache (used by tests). */
export function resetLoggerOnceCache(): void {
  warnedMessages.clear();
}
