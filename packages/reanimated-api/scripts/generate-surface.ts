/**
 * Generates surface.json: every export of types/index.d.ts with its kind
 * (value/type), declaration kind, and declared type text.
 */
import { writeFileSync } from 'node:fs';
import path from 'node:path';
import ts from 'typescript';

const PKG = path.resolve(import.meta.dirname, '..');
const ROOT = path.resolve(PKG, '../..');
const ENTRY = path.join(PKG, 'types/index.d.ts');
const WORKLETS_TYPES = path.join(ROOT, 'packages/worklets-api/types/index.d.ts');
const APP_NODE_MODULES = path.join(ROOT, 'device/app/node_modules');

const program = ts.createProgram([ENTRY], {
  strict: true,
  noEmit: true,
  skipLibCheck: true,
  target: ts.ScriptTarget.ES2022,
  module: ts.ModuleKind.ESNext,
  moduleResolution: ts.ModuleResolutionKind.Bundler,
  jsx: ts.JsxEmit.ReactJSX,
  paths: {
    'react-native-worklets': [WORKLETS_TYPES],
    'react': [path.join(APP_NODE_MODULES, '@types/react/index.d.ts')],
    'react-native': [path.join(APP_NODE_MODULES, 'react-native/types/index.d.ts')],
    'react-native-svg': [path.join(APP_NODE_MODULES, 'react-native-svg/lib/typescript/index.d.ts')],
  },
});

const checker = program.getTypeChecker();
const source = program.getSourceFile(ENTRY);
if (!source) throw new Error(`cannot load ${ENTRY}`);
const moduleSymbol = checker.getSymbolAtLocation(source);
if (!moduleSymbol) throw new Error('index.d.ts has no module symbol');

interface Entry {
  name: string;
  value: boolean;
  type: boolean;
  declaration: string;
  declaredIn: string;
  typeParameters?: { required: number; max: number };
}

const entries: Entry[] = [];
for (const exported of checker.getExportsOfModule(moduleSymbol)) {
  const sym = exported.flags & ts.SymbolFlags.Alias ? checker.getAliasedSymbol(exported) : exported;
  const decl = sym.declarations?.[0];
  const isTypeOnlyExport = exported.declarations?.some(
    (d) =>
      ts.isExportSpecifier(d) &&
      (d.isTypeOnly ||
        (ts.isNamedExports(d.parent) && ts.isExportDeclaration(d.parent.parent) && d.parent.parent.isTypeOnly))
  ) ?? false;
  const isValue = !isTypeOnlyExport && (sym.flags & ts.SymbolFlags.Value) !== 0;
  const entry: Entry = {
    name: exported.name,
    value: isValue,
    type: (sym.flags & ts.SymbolFlags.Type) !== 0,
    declaration: decl ? ts.SyntaxKind[decl.kind] : 'unknown',
    declaredIn: decl ? path.relative(path.join(PKG, 'types'), decl.getSourceFile().fileName) : 'unknown',
  };
  if ((sym.flags & ts.SymbolFlags.Type) !== 0 && decl) {
    const params =
      ts.isInterfaceDeclaration(decl) || ts.isTypeAliasDeclaration(decl) || ts.isClassDeclaration(decl)
        ? decl.typeParameters ?? ts.factory.createNodeArray()
        : ts.factory.createNodeArray<ts.TypeParameterDeclaration>();
    entry.typeParameters = { required: params.filter((p) => !p.default).length, max: params.length };
  }
  entries.push(entry);
}
entries.sort((a, b) => a.name.localeCompare(b.name));

const out = {
  package: 'react-native-reanimated',
  version: '4.8.0',
  generatedBy: 'packages/reanimated-api/scripts/generate-surface.ts',
  counts: {
    total: entries.length,
    values: entries.filter((e) => e.value).length,
    typeOnly: entries.filter((e) => !e.value).length,
  },
  exports: entries,
};
writeFileSync(path.join(PKG, 'surface.json'), JSON.stringify(out, null, 2) + '\n');
console.log(`surface.json: ${out.counts.total} exports (${out.counts.values} values, ${out.counts.typeOnly} type-only)`);
