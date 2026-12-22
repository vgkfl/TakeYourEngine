"""Generate private font bytes from the verified offline RmlUi OFL fixture."""
import pathlib
import sys

source = pathlib.Path(sys.argv[1]).read_bytes()
target = pathlib.Path(sys.argv[2])
target.parent.mkdir(parents=True, exist_ok=True)
text = '#pragma once\nnamespace tye::ui {\ninline constexpr unsigned char DefaultUiFont[]={\n'
text += ',\n'.join(','.join(str(v) for v in source[i:i+64]) for i in range(0, len(source), 64))
text += '\n};\n}\n'
if not target.exists() or target.read_text() != text:
    target.write_text(text)
