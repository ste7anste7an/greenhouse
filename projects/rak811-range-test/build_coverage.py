"""Build the same WisNode UART driver as the Greenhouse firmware."""

from pathlib import Path

Import("env")

repository = Path(env.subst("$PROJECT_DIR")).parents[1]
env.BuildSources("$BUILD_DIR/greenhouse-radio", str(repository / "src/shared"), "+<GreenhouseLora.cpp>")
