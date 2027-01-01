# Making videos with Pocketlux

Instructions for AI agents. Work in this loop:

1. Write a scene file (JSON, below).
2. `pocketlux check scene.json` lists every mistake at once. Fix them all.
3. `pocketlux still scene.json --at 1.5 -o look.png` draws one moment in about a second. **Look at the picture.**
   Check the start, the middle and the end before rendering.
4. `pocketlux render scene.json -o video.mp4`. Progress goes to stderr. Exit code 0 means the video is complete.

## Scene file

Every field is optional unless marked. Unknown fields are errors. Distances are metres, `y` is up, angles are degrees,
colours are linear 0 to 1, times are seconds.

```json
{
  "width": 1280, "height": 720, "fps": 30, "seconds": 5, "exposure": 1, "fog": 0,
  "camera": { "position": [4, 3, 6], "target": [0, 0, 0], "fov": 40 },
  "sun": { "direction": [0.5, 0.8, 0.4], "color": [1, 0.95, 0.86], "strength": 1 },
  "sky": { "top": [0.07, 0.17, 0.42], "horizon": [0.4, 0.52, 0.68], "ground": [0.12, 0.11, 0.1], "strength": 1 },
  "materials": [{ "name": "gold", "color": [1, 0.72, 0.28], "metallic": 1, "roughness": 0.2, "emission": 0, "opacity": 1, "texture": "file.png" }],
  "objects": [{ "name": "ring", "shape": "torus", "material": "gold", "position": [0, 1, 0], "rotation": [0, 0, 0], "scale": [1, 1, 1], "parent": "" }],
  "lights": [{ "name": "lamp", "position": [0, 2, 0], "color": [1, 1, 1], "strength": 10, "reach": 15 }],
  "animate": [{ "target": "ring", "property": "rotation", "repeat": false, "keys": [
    { "at": 0, "value": [0, 0, 0], "ease": "linear" }, { "at": 5, "value": [0, 360, 0] }] }]
}
```

- `shape` is `box`, `sphere`, `plane`, `cylinder`, `cone` or `torus`. Each fits a 1 metre cube centred on its position, so a
  box of height 2 standing on the ground has `"scale": [1, 2, 1], "position": [0, 1, 0]`.
- Use `"model": "file.glb"` instead of `shape` for a Blender model. Its own movement plays by itself. The path is relative to the scene file.
  A `material` replaces the model's own.
- `parent` must be listed before its children.
- Animate `position`, `rotation` or `scale` of an object; `position`, `color` or `strength` of a light;
  `position`, `target` or `fov` of `"camera"`.
- `ease` shapes the way to the next key: `smooth` (default), `linear`, `in`, `out`, `hold`.
- At most 16 lights. Only the sun casts shadows.

## From Blender

`blender -b file.blend --python-expr "import bpy; bpy.ops.export_scene.gltf(filepath='scene.glb', export_apply=True)"`

Blender's `(x, y, z)` becomes `(x, z, -y)` here.
