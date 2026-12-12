# TV Stream desktop development image: builds and runs the native client
# and the host-side codec tools without host or Homebrew libraries.
# tools/dev/desktop.sh builds it, compiles in it and runs the client in a
# distrobox made from it. VS Code's Dev Containers uses the same file.
FROM registry.fedoraproject.org/fedora:45

# RPM Fusion supplies the full FFmpeg used by gst-libav (H.264 decoding for
# the 720p hardware mode) and by the VMAF/SSIM quality sweeps.
RUN dnf -y install \
      "https://mirrors.rpmfusion.org/free/fedora/rpmfusion-free-release-45.noarch.rpm" \
  && dnf -y swap ffmpeg-free ffmpeg --allowerasing \
  && dnf -y install \
      gcc-c++ clang lld cmake ninja-build pkgconf-pkg-config git glslang \
      SDL3-devel libjpeg-turbo-devel ncnn-devel \
      gstreamer1-devel gstreamer1-plugins-base-devel \
      gstreamer1-plugins-good gstreamer1-plugins-bad-free gstreamer1-libav \
      pipewire-pulseaudio pulseaudio-libs mesa-dri-drivers mesa-vulkan-drivers vulkan-loader \
      python3 nodejs openssh-clients iproute util-linux procps-ng \
  && dnf clean all \
  && useradd --create-home --uid 1000 vscode
