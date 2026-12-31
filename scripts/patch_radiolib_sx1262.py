"""Bound the SX1262 BUSY waits in the gateways' pinned RadioLib dependency."""

from pathlib import Path

Import("env")

source = (
    Path(env.subst("$PROJECT_LIBDEPS_DIR"))
    / env.subst("$PIOENV")
    / "RadioLib/src/modules/SX126x/SX126x.cpp"
)
original = source.read_text()
patched = original

for marker, indent in (
    ("      // wait for BUSY to go low (= PA ramp up done)\n", "      "),
    ("  // wait for calibration completion\n  this->mod->hal->delay(5);\n", "  "),
):
    busy = "while(this->mod->hal->digitalRead(this->mod->getGpio())) {\n"
    old = marker + indent + busy + indent + "  this->mod->hal->yield();\n" + indent + "}\n"
    new = (
        marker
        + indent + "const RadioLibTime_t busyStartedAt = this->mod->hal->millis();\n"
        + indent + busy
        + indent + "  if(this->mod->hal->millis() - busyStartedAt >= this->mod->spiConfig.timeout) {\n"
        + indent + "    return(RADIOLIB_ERR_SPI_CMD_TIMEOUT);\n"
        + indent + "  }\n"
        + indent + "  this->mod->hal->delay(1);\n"
        + indent + "}\n"
    )
    if patched.count(new) == 1:
        continue
    if patched.count(old) != 1:
        raise RuntimeError(f"Unexpected RadioLib source while patching {marker.strip()}")
    patched = patched.replace(old, new)

if patched != original:
    source.write_text(patched)
