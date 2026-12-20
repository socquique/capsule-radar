# PlatformIO pre-build check for envs that use custom_sdkconfig (the LCD 2.1).
#
# With custom_sdkconfig, pioarduino generates sdkconfig.<env> in the project folder and builds
# its own ESP-IDF libraries into the shared framework-arduinoespressif32-libs package. Both
# keep the settings they were made with. After a platform update (a new ESP-IDF), a checkout
# that built the 2.1 before carries those old settings into the new build, and the build still
# succeeds. Deleting only sdkconfig.<env> is not enough: the libraries built from it are kept.
#
# Every sdkconfig records the ESP-IDF version it was first created with
# (CONFIG_IDF_INIT_VERSION), and that line survives being carried forward. If either file was
# first created by a different ESP-IDF than the installed one, stop and say what to delete.
# This script only reads files; it never deletes anything itself.
#
# Fresh clones and CI have neither file, so the check passes silently. If the installed
# ESP-IDF version can't be read, the check is skipped.

import os
import re

Import("env")  # noqa: F821  (provided by SCons)

platform = env.PioPlatform()
generated = os.path.join(env.subst("$PROJECT_DIR"), "sdkconfig." + env["PIOENV"])
libs_dir = platform.get_package_dir("framework-arduinoespressif32-libs") or ""
libs_sdkconfig = os.path.join(libs_dir, "sdkconfig")  # only present for libraries built here


def installed_idf_version():
    idf_dir = platform.get_package_dir("framework-espidf")
    if not idf_dir:
        return None
    try:
        with open(os.path.join(idf_dir, "tools", "cmake", "version.cmake")) as f:
            text = f.read()
    except OSError:
        return None
    parts = [re.search(r"set\(IDF_VERSION_%s\s+(\d+)\)" % k, text)
             for k in ("MAJOR", "MINOR", "PATCH")]
    if not all(parts):
        return None
    return ".".join(m.group(1) for m in parts)


def init_version(path):
    """The ESP-IDF version an sdkconfig was first created with, or None."""
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            for line in f:
                m = re.match(r'^CONFIG_IDF_INIT_VERSION="([^"]*)"', line)
                if m:
                    return m.group(1)
    except OSError:
        pass
    return None


installed = installed_idf_version()
if installed:
    stale = [(path, ver) for path in (generated, libs_sdkconfig)
             for ver in [init_version(path)] if ver and ver != installed]
    if stale:
        print("")
        print("*** Files left from an older build would carry old ESP-IDF settings into this one ***")
        for path, ver in stale:
            print("    %s was first created by ESP-IDF %s (installed: %s)" % (path, ver, installed))
        print("Delete these, then build again (the 2.1 libraries are rebuilt automatically):")
        if os.path.isfile(generated):
            print("    %s" % generated)
        print("    %s" % libs_dir)
        print("")
        env.Exit(1)
