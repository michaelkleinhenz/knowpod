# Stamps the firmware with its version (the repository's VERSION file) and its board (the
# PlatformIO environment): FW_VERSION and FW_BOARD, used by the updates over the air
# (src/net/ota.cpp).
import os

Import("env")

version_file = os.path.join(env.subst("$PROJECT_DIR"), "..", "VERSION")
version = "0.0.0-dev"
if os.path.exists(version_file):
    with open(version_file) as f:
        version = f.read().strip() or version

env.Append(CPPDEFINES=[
    ("FW_VERSION", env.StringifyMacro(version)),
    ("FW_BOARD", env.StringifyMacro(env.subst("$PIOENV"))),
])
