import re
import zlib
from pathlib import Path

Import("env")

project = Path(env.subst("$PROJECT_DIR"))
build = Path(env.subst("$BUILD_DIR"))
source = (project / "src/gateway/Pages.cpp").read_text(encoding="utf-8")
dashboard = source.split("static const char Dashboard[] PROGMEM =\n", 1)[1]
dashboard = dashboard.split('\n)HTML";', 1)[0] + '\n)HTML"'

# This image always defines GREENHOUSE_LORA_GATEWAY. Keep its HTML branches.
dashboard = re.sub(
    r"^#ifdef GREENHOUSE_LORA_GATEWAY\n(.*?)(?:^#else\n.*?)?^#endif\n",
    r"\1", dashboard + "\n", flags=re.M | re.S,
)
literals = re.compile(r'R"HTML\((.*?)\)HTML"', re.S)
if literals.sub("", dashboard).strip():
    raise ValueError("Unexpected syntax in the static greenhouse dashboard")
html = "".join(literals.findall(dashboard)).encode("utf-8")
if not html.startswith(b"\n<header") or not html.rstrip().endswith(b"</script></body></html>"):
    raise ValueError("Incomplete greenhouse dashboard")

block_size = 2048
blocks = [zlib.compress(html[i:i + block_size], level=9) for i in range(0, len(html), block_size)]
compressed = b"".join(blocks)
data = "\n".join(
    "  " + ", ".join(f"0x{byte:02x}" for byte in compressed[i:i + 16]) + ","
    for i in range(0, len(compressed), 16)
)
sizes = ", ".join(str(len(block)) for block in blocks)
header = (
    "#pragma once\n"
    f"static constexpr size_t DashboardBlockSize = {block_size};\n"
    f"static const uint16_t DashboardBlockLengths[] = {{{sizes}}};\n"
    f"static const uint8_t CompressedDashboard[] PROGMEM = {{\n{data}\n}};\n"
)
build.mkdir(parents=True, exist_ok=True)
output = build / "CompressedDashboard.h"
if not output.exists() or output.read_text(encoding="utf-8") != header:
    output.write_text(header, encoding="utf-8")
env.Append(CPPPATH=[str(build)])
