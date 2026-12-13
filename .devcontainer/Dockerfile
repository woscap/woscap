# Development image for host-side codec tools and benchmarks.
# Build with tools/dev/container.sh image or VS Code Dev Containers.
FROM registry.fedoraproject.org/fedora:45

# RPM Fusion supplies full FFmpeg for the VMAF/SSIM quality sweeps.
RUN dnf -y install \
      "https://mirrors.rpmfusion.org/free/fedora/rpmfusion-free-release-45.noarch.rpm" \
  && dnf -y swap ffmpeg-free ffmpeg --allowerasing \
  && dnf -y install \
      gcc-c++ clang lld cmake ninja-build pkgconf-pkg-config git glslang \
      libjpeg-turbo-devel \
      mesa-dri-drivers mesa-vulkan-drivers vulkan-loader \
      python3 nodejs openssh-clients iproute util-linux procps-ng \
  && dnf clean all \
  && useradd --create-home --uid 1000 vscode
