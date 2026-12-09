Name:       harbour-coachman
Summary:    Android Auto projection for Sailfish OS
Version:    0.1.0
Release:    1
License:    GPLv3+
URL:        https://github.com/IsaakRichards/Coachman
Source0:    %{name}-%{version}.tar.gz

BuildRequires:  cmake >= 3.6
BuildRequires:  pkgconfig(sailfishapp) >= 1.0.2
BuildRequires:  pkgconfig(Qt5Core)
BuildRequires:  pkgconfig(Qt5Qml)
BuildRequires:  pkgconfig(Qt5Quick)
BuildRequires:  pkgconfig(Qt5Network)
BuildRequires:  pkgconfig(Qt5DBus)
BuildRequires:  pkgconfig(gstreamer-1.0)
BuildRequires:  pkgconfig(gstreamer-app-1.0)
BuildRequires:  pkgconfig(gstreamer-video-1.0)
BuildRequires:  pkgconfig(openssl)

Requires:   sailfishsilica-qt5 >= 0.10.9
Requires:   gstreamer1.0-plugins-base
Requires:   gstreamer1.0-plugins-bad
# The hardware H.264 encoder (droidvenc) comes from gstreamer1.0-droid, which phones ship with.

%description
Coachman puts a Sailfish OS phone on a car's Android Auto screen. It speaks
the Android Auto projection protocol to the head unit over wireless (Bluetooth
+ Wi-Fi) or a test connection, and streams H.264 video to the car.

%prep
%setup -q -n %{name}-%{version}

%build
mkdir -p build
cd build
cmake .. \
    -DCMAKE_INSTALL_PREFIX=%{_prefix} \
    -DCMAKE_BUILD_TYPE=Release \
    -DCOACHMAN_BUILD_APP=ON \
    -DCOACHMAN_BUILD_TESTS=OFF \
    -DCOACHMAN_BUILD_TOOLS=OFF
make %{?_smp_mflags}

%install
rm -rf %{buildroot}
cd build
make install DESTDIR=%{buildroot}

%files
%defattr(-,root,root,-)
%{_bindir}/%{name}
%{_datadir}/%{name}
%{_datadir}/applications/%{name}.desktop
%{_datadir}/icons/hicolor/*/apps/%{name}.png
