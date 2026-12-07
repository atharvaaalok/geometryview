// A picture's view, as MCP's render_view and the protocol's picture take it: a named direction or
// an azimuth and elevation, a style and colours by name, cuts along the axes or at any plane, parts
// shown alone, a size, and each triangle's sides if asked. Returned as the renderers take it: the
// style and colours as numbers, and the axis cuts as gcli's text.

export const STYLES = ["illustration", "metal", "clay", "blueprint", "technical", "studio"];
export const COLOURS = ["material", "parts", "mono", "file"];
// Where the camera looks from, as azimuth and elevation in degrees, with Z up.
export const VIEWS = {
  iso: [35, 25], front: [0, 0], back: [180, 0], left: [-90, 0], right: [90, 0],
  top: [0, 89.9], bottom: [0, -89.9],
};

export function viewOf(args) {
  const [azimuth, elevation] = VIEWS[args.view ?? "iso"] ?? VIEWS.iso;
  return {
    width: args.width ?? 1200,
    height: args.height ?? 800,
    azimuth: args.azimuth ?? azimuth,
    elevation: args.elevation ?? elevation,
    perspective: args.perspective ?? false,
    style: Math.max(0, STYLES.indexOf(args.style ?? "illustration")),
    colour: Math.max(0, COLOURS.indexOf(args.colour ?? "parts")),
    section: (args.section ?? [])
      .map(({ axis, at, flip }) => `${axis}${flip ? "-" : ""}${at}`)
      .join(","),
    isolate: args.isolate ?? [],
    overlay: true,
    triangles: args.triangles ?? false,
    planes: args.planes ?? [],
  };
}
