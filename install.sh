#!/bin/bash
# Installs Nudge for the current user: what it needs to build, the app itself
# under ~/.local, and the hourly timer that keeps reminders scheduled.
#
#   ./install.sh              build and install
#   ./install.sh --uninstall  take it out again (reminders and settings stay)
#
# PREFIX=/somewhere installs there instead of ~/.local. NUDGE_NO_DEPS=1 skips
# the package manager, for when Qt 6.5+ and CMake are already there.
set -euo pipefail

repo="${NUDGE_REPO:-https://github.com/zweedz69/nudge.git}"
prefix="${PREFIX:-$HOME/.local}"

say() { printf '\033[1m==>\033[0m %s\n' "$*"; }
warn() { printf '\033[33mwarning:\033[0m %s\n' "$*" >&2; }
die() { printf '\033[31merror:\033[0m %s\n' "$*" >&2; exit 1; }

[[ "$(uname -s)" == Linux ]] || die "Nudge runs on Linux only: it schedules with systemd and notifies over D-Bus."

# systemd's user manager is what waits for a reminder's moment.
have_systemd() { command -v systemctl >/dev/null && systemctl --user show-environment >/dev/null 2>&1; }

# Only for a prefix systemd reads units from; elsewhere the timer is left alone.
timer_reachable() { [[ "$prefix" == "$HOME/.local" || "$prefix" == /usr || "$prefix" == /usr/local ]]; }

as_root() {
  if [[ $EUID -eq 0 ]]; then
    "$@"
  elif command -v sudo >/dev/null; then
    sudo "$@"
  else
    die "Installing packages needs root, and there is no sudo. Install them yourself and run again with NUDGE_NO_DEPS=1: $*"
  fi
}

uninstall() {
  if have_systemd && timer_reachable; then
    systemctl --user disable --now nudge-sync.timer >/dev/null 2>&1 || true
  fi
  rm -f "$prefix/bin/nudge" \
    "$prefix/share/applications/nudge.desktop" \
    "$prefix/share/icons/hicolor/scalable/apps/nudge.svg" \
    "$prefix/lib/systemd/user/nudge-sync.service" \
    "$prefix/lib/systemd/user/nudge-sync.timer" \
    "$prefix/share/licenses/nudge/LICENSE"
  rmdir "$prefix/share/licenses/nudge" 2>/dev/null || true
  if have_systemd; then
    systemctl --user daemon-reload || true
  fi
  say "Nudge is removed from $prefix."
  echo "Your reminders and settings are kept, in ~/.local/share/nudge and ~/.config/nudge."
  echo "A reminder already scheduled may still run once and find nothing to show."
}

install_deps() {
  if command -v pacman >/dev/null; then
    say "Installing what Nudge needs with pacman"
    as_root pacman -S --needed --noconfirm base-devel cmake git qt6-base qt6-declarative qt6-svg qt6-wayland
  elif command -v apt-get >/dev/null; then
    say "Installing what Nudge needs with apt"
    as_root apt-get update
    as_root env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      build-essential cmake git ca-certificates \
      qt6-base-dev qt6-declarative-dev qt6-wayland \
      qml6-module-qtquick qml6-module-qtquick-controls qml6-module-qtquick-layouts \
      qml6-module-qtquick-templates qml6-module-qtquick-window qml6-module-qtqml-workerscript
    # Draws the window's icon; its package was renamed between releases, and Nudge runs without it.
    as_root apt-get install -y --no-install-recommends qt6-svg-plugins 2>/dev/null \
      || as_root apt-get install -y --no-install-recommends libqt6svg6 2>/dev/null || true
  elif command -v dnf >/dev/null; then
    say "Installing what Nudge needs with dnf"
    as_root dnf install -y gcc-c++ make cmake git qt6-qtbase-devel qt6-qtdeclarative-devel qt6-qtsvg qt6-qtwayland
  elif command -v zypper >/dev/null; then
    say "Installing what Nudge needs with zypper"
    as_root zypper --non-interactive install gcc-c++ make cmake git \
      qt6-base-devel qt6-declarative-devel qt6-quickcontrols2-devel qt6-svg qt6-wayland
  else
    warn "No package manager this script knows. Nudge needs a C++17 compiler, CMake 3.21 or newer, and Qt 6.5 or newer (base and declarative); going on in case they are here."
  fi
}

case "${1:-}" in
  "") ;;
  --uninstall) uninstall; exit 0 ;;
  -h | --help) sed -n '2,9s/^# \{0,1\}//p' "$0"; exit 0 ;;
  *) die "Unknown option '$1'. Try --help." ;;
esac

[[ -n "${NUDGE_NO_DEPS:-}" ]] || install_deps

# Run from a checkout it builds that; run on its own it fetches the source.
source_dir="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")" 2>/dev/null && pwd || true)"
if [[ ! -f "$source_dir/CMakeLists.txt" || ! -f "$source_dir/src/Main.qml" ]]; then
  fetched="$(mktemp -d)"
  trap 'rm -rf "$fetched"' EXIT
  say "Fetching Nudge"
  git clone --quiet --depth 1 "$repo" "$fetched/nudge" || die "Could not fetch $repo."
  source_dir="$fetched/nudge"
fi

# Its own build directory, so a developer's build/ with another prefix is left alone.
build_dir="$source_dir/build/install"
say "Building"
cmake -S "$source_dir" -B "$build_dir" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$prefix" >/dev/null \
  || die "CMake could not set up the build. Nudge needs Qt 6.5 or newer with its Quick and DBus development files; run 'cmake -S . -B build/install' to see what is missing."
cmake --build "$build_dir" --target nudge -j"$(nproc)"

say "Installing into $prefix"
cmake --install "$build_dir" >/dev/null

if ! timer_reachable; then
  warn "systemd doesn't read units from $prefix, so nudge-sync.timer is not enabled."
elif have_systemd; then
  systemctl --user daemon-reload
  systemctl --user enable --now nudge-sync.timer
  say "nudge-sync.timer is on: reminders are set again at login and every hour."
else
  warn "No systemd user session here. The window, the terminal commands and ntfy work, but this computer won't notify you by itself."
fi

say "Nudge is installed. Open it from the app launcher, or run: nudge"
case ":$PATH:" in
  *":$prefix/bin:"*) ;;
  *) warn "$prefix/bin is not on your PATH. Add it, for the launcher and the reminders to find nudge: export PATH=\"$prefix/bin:\$PATH\"" ;;
esac
