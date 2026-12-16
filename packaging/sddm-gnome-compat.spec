Name:           sddm-gnome-compat
Version:        0.1.0
Release:        1%{?dist}
Summary:        GNOME lock-screen compatibility service for SDDM

License:        GPL-2.0-only
URL:            https://github.com/SakibShahariar/sddm-for-gnome
Source0:        %{name}-%{version}.tar.gz

BuildRequires:  gcc
BuildRequires:  pkgconfig(gio-2.0)
BuildRequires:  pkgconfig(gio-unix-2.0)
BuildRequires:  pam-devel
Requires:       systemd
Requires:       pam
# NOTE: no package-level Conflicts with gdm on purpose — GDM must remain
# installable as the rollback display manager. Mutual exclusion is
# handled at runtime by the unit (Conflicts=gdm.service) and by the
# daemon refusing to own the name when it is already taken.
# Intentionally not Requires: sddm — the daemon only needs SDDM's
# Seat.SwitchToGreeter D-Bus API *if* switch-user is exercised, and
# must also be usable for diagnosing lock behaviour without it.

%description
sddm-gnome-compat provides the slice of GDM's D-Bus protocol
(org.gnome.DisplayManager Manager + UserVerifier reauthentication
channel) that GNOME Shell needs in order to create and use its native
lock screen when SDDM is the display manager. Password-mechanism
reauthentication via PAM only (MVP); see RESEARCH.md in this package's
documentation directory for the full architecture audit.

%prep
%autosetup -p1

%build
make %{make_build} PREFIX=%{_prefix}

%install
make install DESTDIR=%{buildroot} PREFIX=%{_prefix}
install -Dm0644 RESEARCH.md README.md \
    %{buildroot}%{_docdir}/sddm-for-gnome/

%post
%systemd_post sddm-gnome-compat.service

%preun
%systemd_preun sddm-gnome-compat.service

%postun
%systemd_postun_with_restart sddm-gnome-compat.service

%files
%license LICENSE
%{_libexecdir}/sddm-gnome-compat
%{_unitdir}/sddm-gnome-compat.service
%{_datadir}/dbus-1/system.d/org.gnome.DisplayManager.conf
/usr/lib/pam.d/sddm-gnome-unlock-password
/usr/lib/pam.d/sddm-gnome-unlock-fingerprint
%dir %{_docdir}/sddm-for-gnome
%{_docdir}/sddm-for-gnome/README.md
%{_docdir}/sddm-for-gnome/RESEARCH.md

%changelog
* Wed Dec 16 2026 Sakib Shahariar <sakib209870@gmail.com> - 0.1.0-1
- Initial password-only MVP (#1): org.gnome.DisplayManager compat
  daemon with private reauthentication channels and PAM workers,
  validated by host protocol tests pending VM integration.
