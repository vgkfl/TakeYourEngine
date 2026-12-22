# TYE file icons

Original TYE artwork, separate from the credited Infernux icon set.
The SVG masters use paths only: no fonts, linked images, gradients, or background.
Each icon has a 64 × 64 viewBox and a transparent 128 × 128 PNG export for native
GPU rendering, including Retina displays. The webpage uses the same SVG masters.

| Asset | Meaning | Extensions |
| --- | --- | --- |
| folder | Amber folder | Directory |
| file | Slate blank document | Unknown file, symlink |
| texture | Green landscape frame | .png, .jpg, .jpeg, .tga, .bmp, .webp |
| model | Blue cube | .fbx, .obj, .gltf, .glb |
| text | Neutral document with lines | .txt |
| readme | Blue document with information badge | .md |
| audio | Purple document with musical notes | .wav, .mp3, .ogg |
| font | Warm neutral document, Aa | .ttf, .otf |
| script | Violet document, Py | .py |
| material | Shaded swatch sphere, rose | .mat, .material |
| cpp-source | Blue document, C++ | .cpp, .cc, .cxx |
| cpp-header | Amber document, H++ | .hpp, .hh, .hxx, .chh |
| c-source | Teal document, C | .c |
| c-header | Yellow document, H | .h |

Extension matching is case insensitive. `.h` denotes a header file without
inferring its language from its contents; the H++ badge denotes a C++ header
extension. `.chh` is retained as an alias from the docs/design request.
Material icons identify files only; actual rendered material thumbnails in the
Inspector remain previews of the referenced resource. Imported FBX materials
are not fabricated as standalone files. This mapping does not add an importer.

To refresh PNG exports on macOS:

```sh
for name in folder file texture model text readme audio font script material cpp-source cpp-header c-source c-header; do
  sips -s format png "$name.svg" --out "$name.png"
done
```
