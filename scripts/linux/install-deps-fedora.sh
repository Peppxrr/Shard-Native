#!/usr/bin/env bash
# Build dependencies for Shard Native on Fedora (reference distro), with RPM
# Fusion enabled for the full system FFmpeg. Run once:
#   sudo bash scripts/linux/install-deps-fedora.sh
#
# Also installs the tools vcpkg needs to build SDL3/RmlUi/FreeType/SQLite/
# ixwebsocket, the Linux platform libraries (Wayland, libsystemd, etc.) and the
# small programs docs/LINUX.md uses to find out why something does not work.
set -euo pipefail

if ! rpm -q rpmfusion-free-release >/dev/null 2>&1; then
  echo "RPM Fusion (free) is required for ffmpeg-devel and x264-devel:" >&2
  echo "  https://rpmfusion.org/Configuration" >&2
  exit 1
fi

dnf install -y --allowerasing \
  cmake ninja-build gcc gcc-c++ git curl zip unzip tar pkgconf-pkg-config \
  autoconf autoconf-archive automake libtool bison flex perl python3 patch file which \
  perl-IPC-Cmd perl-FindBin perl-File-Compare \
  squashfs-tools dotnet-runtime-10.0 \
  ffmpeg-devel x264-devel openssl openssl-devel libcurl-devel osslsigncode jq \
  wayland-devel wayland-protocols-devel libxkbcommon-devel \
  libX11-devel libxcb-devel libXcursor-devel libXext-devel libXi-devel libXinerama-devel libXrandr-devel \
  libXcomposite-devel libXdamage-devel libXfixes-devel libXrender-devel libXtst-devel \
  mesa-libEGL-devel mesa-libGL-devel libglvnd-devel libdrm-devel \
  vulkan-headers vulkan-loader-devel \
  pipewire-devel pulseaudio-libs-devel libva-devel \
  systemd-devel glib2-devel \
  freetype-devel fontconfig-devel libpng-devel \
  hwdata libva-utils vulkan-tools pipewire-utils
