/**
 * Registers the TypeScript resolve hook used by `npm run test:unit`.
 */
import { register } from 'node:module';

register('./ts-resolver.mjs', import.meta.url);
