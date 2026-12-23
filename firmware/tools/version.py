"""PlatformIO pre-build script: takes the firmware version from the VERSION file at the repo root."""

import os

Import("env")  # noqa: F821 - provided by PlatformIO

with open(os.path.join(env["PROJECT_DIR"], "..", "VERSION"), encoding="utf-8") as file:  # noqa: F821
    version = file.read().strip()
env.Append(CPPDEFINES=[("FIRMWARE_VERSION", env.StringifyMacro(version))])  # noqa: F821
