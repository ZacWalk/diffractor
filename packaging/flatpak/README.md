# Flatpak

`com.diffractor.Diffractor.yml` builds Diffractor into a Flatpak from the checkouts beside this repository -
diffractor, libdesktop, libfiles, lib64 and libmug - rather than from their pins.

- Install `flatpak`, `flatpak-builder` and the runtime once:
  `flatpak install --user flathub org.freedesktop.Platform//26.08 org.freedesktop.Sdk//26.08`.
- Build and install from this folder with the network on, as CMake fetches the pinned third-party archives, and the
  directories on Linux's own filesystem: under WSL's `/mnt/c` CMake cannot rename what it fetches.
- WSL has no D-Bus system bus, without which flatpak 1.14 stops at `error: Could not connect`: run each command as
  `dbus-run-session -- env DBUS_SYSTEM_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS" flatpak ...`.

```bash
D=~/.cache/flatpak-diffractor
flatpak-builder --user --force-clean --state-dir=$D/state --repo=$D/repo $D/build com.diffractor.Diffractor.yml
flatpak build-bundle --runtime-repo=https://dl.flathub.org/repo/flathub.flatpakrepo $D/repo $D/diffractor-1.27.5.flatpak com.diffractor.Diffractor
flatpak install --user -y --bundle $D/diffractor-1.27.5.flatpak
flatpak run com.diffractor.Diffractor
```

Like every Linux build it has no update check of its own: Flatpak updates it. Its launcher,
icons and AppStream metadata are in [../linux](../linux), which `cmake --install` lays out for any prefix. The bundle
names Flathub as its runtime's source, so installing it where the runtime is missing offers to fetch it.

The bundle leaves out `com.diffractor.Diffractor.Debug`, the debug information of exactly this build, which the
repository keeps. A crash report resolves only against the build it names by its build id
([crash](../../docs/crash.md#8-linux-reports)), so for every bundle handed out keep the repository, or a bundle of
the extension:

```bash
flatpak build-bundle --runtime $D/repo $D/diffractor-1.27.5.Debug.flatpak com.diffractor.Diffractor.Debug
```
