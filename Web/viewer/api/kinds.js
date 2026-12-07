// What kind of model a file is, by its name's extension, as `describe`, the `model` event and a
// manifest command's `when` say it: "step" (.step, .stp) or "stl"; null for anything else.

export const kFileKinds = ["step", "stl"];

export function fileKind(name) {
  const extension = /\.([A-Za-z0-9]+)$/.exec(String(name ?? ""))?.[1]?.toLowerCase();
  if (extension === "step" || extension === "stp") return "step";
  return extension === "stl" ? "stl" : null;
}
