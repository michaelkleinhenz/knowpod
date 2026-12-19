# Stamps the firmware for the updates over the air (src/net/ota.cpp): FW_VERSION (the
# repository's VERSION file), FW_BOARD (the PlatformIO environment), FW_LABEL (the board's
# name in the release files, knowpod-<version>-<label>.bin) and FW_REPO (the GitHub
# repository whose releases it installs; KNOWPOD_FIRMWARE_REPO overrides it for forks).
import os

Import("env")

version_file = os.path.join(env.subst("$PROJECT_DIR"), "..", "VERSION")
version = "0.0.0-dev"
if os.path.exists(version_file):
    with open(version_file) as f:
        version = f.read().strip() or version

# Must match the labels in .github/workflows/desktop.yml
LABELS = {
    "reterminal-sticky": "sticky",
    "esp32-s3-epaper-397": "epaper-397",
    "esp32-c6-epaper-154": "epaper-154",
}
board = env.subst("$PIOENV")
repo = os.environ.get("KNOWPOD_FIRMWARE_REPO", "michaelkleinhenz/knowpod")

env.Append(CPPDEFINES=[
    ("FW_VERSION", env.StringifyMacro(version)),
    ("FW_BOARD", env.StringifyMacro(board)),
    ("FW_LABEL", env.StringifyMacro(LABELS.get(board, board))),
    ("FW_REPO", env.StringifyMacro(repo)),
])
