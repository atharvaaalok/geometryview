#!/usr/bin/env python3
"""Marks what you click: each part you click in the viewer becomes an item of a layer of this
program's own, toned and listed in the Annotations card. Start GeometryView first
(`npx geometryview`), then:

    python3 mark_picks.py [model.step]

Ctrl-C stops it; its layer stays until you close it in the viewer.
"""

import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
from geometryview_client import ViewerError, connect  # noqa: E402

viewer = connect(client={"name": "mark-picks.py", "version": "1.0.0"})
layer = {"schema": "geometryview.annotations/1", "id": "picks", "title": "Picked", "items": []}
try:
    if len(sys.argv) > 1:
        viewer.request("open", {"path": os.path.abspath(sys.argv[1])})
    viewer.request("layers.set", layer)
except ViewerError as error:  # no model open, say: name one, or open one in the viewer first
    sys.exit(f"{error}\nOpen a model in the viewer, or name one: python3 mark_picks.py model.step")
viewer.subscribe(["pick"])
print("Click parts in the viewer to mark them. Ctrl-C to stop.")

try:
    for event, pick in viewer.events():
        if event != "pick" or not pick.get("path"):
            continue  # nothing there, or one of the layer's own marks
        number = len(layer["items"]) + 1
        item = {"id": f"pick-{number}", "title": f"{pick['name']}, face {pick['face']}", "label": str(number),
                "emphasis": [{"target": {"occurrence": pick["path"]}, "tone": "accent"}],
                "shapes": [{"kind": "point", "at": pick["point"]}]}
        layer["items"].append(item)
        report = viewer.request("layers.patch", {"id": "picks", "items": {"set": [item]}})
        at = ", ".join(f"{v:.1f}" for v in pick["point"])
        print(f"pick-{number}: {pick['name']} at {at} mm ({report['targets']['ok']} of {number} found)")
except KeyboardInterrupt:
    viewer.close()
except ConnectionError as error:  # the viewer stopped, or the person disconnected this program
    print(error)
