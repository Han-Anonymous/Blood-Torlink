mpv (bundled native player)
===========================

Torlink Desktop bundles mpv.exe to decode local video files directly with its
built-in FFmpeg/libass/hardware-decoding stack. This is the shinchiro Windows
build:

  Version: mpv v0.42.0-269-gafd386480 (build 20261210)
  Source:  https://github.com/mpv-player/mpv
  Builds:  https://github.com/shinchiro/mpv-winbuild-cmake/releases
  Archive: mpv-x86_64-20261210-git-afd386480c.7z
  SHA-256 (mpv.exe): 96339a3869bdbaeb4dde87bd38bada73dfdd7ac36a9b8b3139a27d947e5dc1f0

License: GNU General Public License version 2 or later (GPLv2+), see
mpv-COPYING.txt and mpv-Copyright.txt. Source code is available from the
upstream project and the mpv-winbuild-cmake build scripts.

mpv is launched as a separate process (tools\mpv.exe) and embedded in the
Torlink theater window; it is not linked into torlink.exe.
