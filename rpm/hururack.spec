# hururack.spec — an ordered LADSPA chain behind one virtual PipeWire sink,
# with its control window.
#
# hururack (https://github.com/wegweg7979/hururack, MIT) is a C CLI/ctl
# (Makefile) plus a Qt6 Quick window (CMake via bin/gui-build). The spec
# builds both in %build so the package is complete in one go. tools/pwset
# (the live parameter sender) needs pipewire-devel at build time; at
# runtime it only needs libpipewire-0.3, which every image already has.
#
# COPR-safe: every dependency is a BuildRequires and the build needs no
# network. Source0 is the GitHub tag archive; bin/spec-sources pins its
# sha256 in hururack.spec.sources after the tag exists.

%global debug_package %{nil}

Name:           hururack
Version:        0.2.0
Release:        1%{?dist}
Summary:        PipeWire LADSPA rack: ordered plugin chain behind one virtual sink

License:        MIT
URL:            https://github.com/wegweg7979/hururack

Source0:        %{url}/archive/refs/tags/v%{version}/%{name}-%{version}.tar.gz

ExclusiveArch:  x86_64

BuildRequires:  gcc
BuildRequires:  gcc-c++
BuildRequires:  make
BuildRequires:  cmake
BuildRequires:  pkgconf-pkg-config
BuildRequires:  desktop-file-utils
BuildRequires:  pipewire-devel
BuildRequires:  qt6-qtbase-devel
BuildRequires:  qt6-qtdeclarative-devel

# Runtime: the CLI/ctl shell out to wpctl/pactl (WirePlumber/PulseAudio
# clients, in every image) and the window needs the Qt runtime + the
# Wayland platform plugin. pwset links libpipewire-0.3, pulled in by
# pipewire itself; hururack-ctl resolves it by name and degrades to the
# apply-restart path when it is absent, so it is not a hard Requires.
Requires:       qt6-qtbase
Requires:       qt6-qtdeclarative
Requires:       qt6-qtwayland
Requires:       pipewire

%description
hururack puts an ordered chain of stereo LADSPA plugins behind one
virtual PipeWire sink (rack.sink): system audio (or a chosen input
source) flows through your slots in order to your chosen output.
Add, remove and reorder slots from the CLI or the window; per-slot
Bypass toggles live through the chain's runtime Props params (the
bundled pwset helper) with no PipeWire restart, falling back to
apply-restart when the live send is unavailable.

%prep
%autosetup -p1 -n %{name}-%{version}

%build
make %{?_smp_mflags}
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j "$(nproc)"

%install
install -D -m 0755 hururack %{buildroot}%{_bindir}/hururack
install -D -m 0755 bin/hururack-ctl %{buildroot}%{_bindir}/hururack-ctl
install -D -m 0755 tools/pwset %{buildroot}%{_bindir}/pwset
install -D -m 0755 build/hururack-gui %{buildroot}%{_bindir}/hururack-gui
install -D -m 0644 pkgbuild/hururack-gui.desktop \
  %{buildroot}%{_datadir}/applications/hururack-gui.desktop
install -D -m 0644 pkgbuild/hururack-gui.svg \
  %{buildroot}%{_datadir}/icons/hicolor/scalable/apps/hururack-gui.svg

%check
# Only the desktop entry is validated here. The GUI test suite needs the
# user's scanned LADSPA catalog (hurusat/flexeq/speechfit .so files under
# ~/.local/lib/ladspa), which a bare build chroot does not have — the
# suite fails on an empty catalog there (verified: COPR chroot, 8 fails,
# 4 skips, slotCount 0). It runs green on the host image via bin/gui-test.
desktop-file-validate %{buildroot}%{_datadir}/applications/hururack-gui.desktop

%files
%doc README.md docs/screenshot.png
%{_bindir}/hururack
%{_bindir}/hururack-ctl
%{_bindir}/pwset
%{_bindir}/hururack-gui
%{_datadir}/applications/hururack-gui.desktop
%{_datadir}/icons/hicolor/scalable/apps/hururack-gui.svg

%changelog
* Mon Dec 28 2026 wegweg7979 <diode-crumble-0h@icloud.com> - 0.2.0-1
- First COPR release. Per-slot Bypass is a highlighted header button;
  slots with their own editor windows carry no generic sliders.
- Instant slot bypass: tools/pwset sends the chain's runtime Props
  param (hururack-ctl bypass-slot), so Bypass flips live with no
  PipeWire restart; the GUI falls back to apply-restart when the
  live send fails. rack.conf is re-read before every edit and
  watched, so external writes (hururack set, hand edits) survive.
