Name:       harbour-coachman
Summary:    Android Auto projection for Sailfish OS
Version:    0.1.0
Release:    1
License:    GPLv3+
URL:        https://github.com/IsaakRichards/Coachman
Source0:    %{name}-%{version}.tar.gz

# The neural Czech voice bundles prebuilt libraries (sherpa-onnx, onnxruntime) under
# the app's data dir. Don't let RPM turn their sonames into unmet dependencies, and
# don't advertise them as provides.
%global __requires_exclude ^lib(onnxruntime|sherpa-onnx).*\\.so.*$
%global __provides_exclude_from ^%{_datadir}/%{name}/piper/.*$

BuildRequires:  cmake >= 3.6
BuildRequires:  pkgconfig(sailfishapp) >= 1.0.2
BuildRequires:  pkgconfig(Qt5Core)
BuildRequires:  pkgconfig(Qt5Gui)
BuildRequires:  pkgconfig(Qt5Qml)
BuildRequires:  pkgconfig(Qt5Quick)
BuildRequires:  pkgconfig(Qt5Network)
BuildRequires:  pkgconfig(Qt5DBus)
BuildRequires:  pkgconfig(Qt5Positioning)
BuildRequires:  pkgconfig(sqlite3)
BuildRequires:  pkgconfig(openssl)
BuildRequires:  pkgconfig(libpulse)
BuildRequires:  pkgconfig(libpulse-simple)

Requires:   sailfishsilica-qt5 >= 0.10.9
Requires(post): systemd
Requires(preun): systemd
Requires(postun): systemd
# H.264 encoding (OpenH264) and speech (Flite) are built in; tools/fetch-openh264.sh and
# tools/fetch-flite.sh get their sources before the build.

%description
Coachman puts a Sailfish OS phone on a car's Android Auto screen. It speaks
the Android Auto projection protocol to the head unit over wireless (Bluetooth
+ Wi-Fi) or USB, and streams H.264 video to the car. Wired mode uses a small
root helper (coachman-usbd) that turns the USB port into an Android accessory.

%prep
%setup -q -n %{name}-%{version}

%build
mkdir -p build
cd build
cmake .. \
    -DCMAKE_INSTALL_PREFIX=%{_prefix} \
    -DCMAKE_BUILD_TYPE=Release \
    -DCOACHMAN_VERSION=%{version}-%{release} \
    -DCOACHMAN_BUILD_APP=ON \
    -DCOACHMAN_BUILD_TESTS=OFF \
    -DCOACHMAN_BUILD_TOOLS=OFF \
    -DCOACHMAN_BUILD_USBD=ON \
    -DCOACHMAN_WIRELESS=ON
make %{?_smp_mflags}

%install
rm -rf %{buildroot}
cd build
make install DESTDIR=%{buildroot}

%post
systemctl daemon-reload || :
systemctl enable coachman-usbd.service || :
systemctl restart coachman-usbd.service || :

%preun
if [ $1 -eq 0 ]; then
    systemctl stop coachman-usbd.service || :
    systemctl disable coachman-usbd.service || :
fi

%postun
systemctl daemon-reload || :

%files
%defattr(-,root,root,-)
%{_bindir}/%{name}
/usr/libexec/%{name}/coachman-usbd
/usr/lib/systemd/system/coachman-usbd.service
%{_datadir}/%{name}
%{_datadir}/applications/%{name}.desktop
%{_datadir}/icons/hicolor/*/apps/%{name}.png
