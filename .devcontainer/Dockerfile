FROM fedora:43
RUN dnf -y install gcc-c++ cmake ninja-build pkgconf-pkg-config git     SDL3-devel gstreamer1-devel gstreamer1-plugins-base-devel     python3 nodejs openssh-clients util-linux && dnf clean all     && useradd --create-home --uid 1000 vscode
