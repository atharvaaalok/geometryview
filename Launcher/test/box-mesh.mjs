// A box around [min, max], widened by `margin` of its size each side, as a drawing's mesh:
// positions flat, triangles counter-clockwise seen from outside.
export function boxMesh(min, max, margin = 0.05) {
  const low = min.map((v, k) => v - (max[k] - min[k]) * margin);
  const high = max.map((v, k) => v + (max[k] - min[k]) * margin);
  const positions = [];
  for (let corner = 0; corner < 8; ++corner) {
    positions.push(corner & 1 ? high[0] : low[0], corner & 2 ? high[1] : low[1], corner & 4 ? high[2] : low[2]);
  }
  const quads = [[0, 4, 6, 2], [1, 3, 7, 5], [0, 1, 5, 4], [2, 6, 7, 3], [0, 2, 3, 1], [4, 5, 7, 6]];
  const triangles = quads.flatMap(([a, b, c, d]) => [a, b, c, a, c, d]);
  return { positions, triangles };
}
