/**
 * Resolve hook that lets the unit tests import the TypeScript sources with
 * extensionless specifiers (`./colors`), exactly like the source tree does.
 */
export async function resolve(specifier, context, nextResolve) {
  if (specifier.startsWith('.') && !/\.[cm]?[jt]s$/.test(specifier)) {
    try {
      return await nextResolve(`${specifier}.ts`, context);
    } catch {
      // Fall through to the default resolution below.
    }
  }
  return nextResolve(specifier, context);
}
