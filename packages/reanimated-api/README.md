# @bench/reanimated-api

The public interface a candidate must match to be a drop-in replacement for `react-native-reanimated` **4.8.0** (the pinned baseline; see `docs/UPSTREAM-PIN.md`).

- `types/`: the TypeScript declarations published in `react-native-reanimated@4.8.0` (`lib/typescript`), unchanged except for removed source-map comments and `import type` in `workletFunctions.native.d.ts`. These are interface only; they contain no implementation.
- `surface.json`: generated list of every export of `index`, with whether it is a value or a type and its declared type. Regenerate with `npm run generate -w @bench/reanimated-api` after changing the pin.
- `scripts/check-surface.ts`: type-checks a candidate's entry point against `types/index.d.ts` (every value export present and assignable, every type export present).

## Attribution

`types/` is derived from react-native-reanimated (https://github.com/software-mansion/react-native-reanimated), MIT License. The package's own license file is reproduced in `LICENSE-UPSTREAM`; the repository's license is Copyright (c) 2016 Software Mansion.
