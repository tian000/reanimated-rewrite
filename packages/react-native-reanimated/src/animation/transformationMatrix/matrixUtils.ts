/**
 * Clean-room 4x4 affine matrix interpolation utilities.
 */
export type AffineMatrixFlat = [
  number, number, number, number,
  number, number, number, number,
  number, number, number, number,
  number, number, number, number,
];

export interface PreparedMatrixInterpolation {
  from: AffineMatrixFlat;
  to: AffineMatrixFlat;
}

export function prepareMatrixInterpolation(
  from: AffineMatrixFlat,
  to: AffineMatrixFlat
): PreparedMatrixInterpolation {
  'worklet';
  return { from: [...from] as AffineMatrixFlat, to: [...to] as AffineMatrixFlat };
}

export function interpolateMatrix(
  progress: number,
  prepared: PreparedMatrixInterpolation
): AffineMatrixFlat {
  'worklet';
  const out = new Array<number>(16);
  for (let i = 0; i < 16; i += 1) {
    out[i] = prepared.from[i] + (prepared.to[i] - prepared.from[i]) * progress;
  }
  return out as AffineMatrixFlat;
}
