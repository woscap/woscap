# Run from the repository root in the TV builder. Recompile all project
# sources on each invocation. Podman caches dependencies, Go caches objects.
SHELL := /bin/bash
.DELETE_ON_ERROR:
diag := $(CURDIR)/tools/diagnostics
out := build/4k30-test/build
large := build/1440p-stream
paired := build/paired
ff := /opt/ffmpeg
cc := aarch64-linux-gnu-gcc
cxx := aarch64-linux-gnu-g++
common := -O3 -Wall -Wextra -Werror -pthread -static
dimensions := -DWOSCAP_RING_WIDTH=2560 -DWOSCAP_RING_HEIGHT=1440
jpeg := $(diag)/jpeg-shared
audio := $(CURDIR)/apps/tv/audio
jpeg_sources := $(jpeg)/main.c $(diag)/direct-mjpeg/direct-mjpeg.c $(diag)/jpeg-tiles/tile-sender.c
jpeg_flags := -DWOSCAP_JPEG_SHARED -DWOSCAP_JPEG_WORKERS=3 -I$(jpeg) -I$(audio) \
    -I$(diag)/jpeg-tiles -I$(diag)/direct-mjpeg -I$(diag)/x264-shared -I/opt/jpeg -I/opt/jpeg-build
turbo := /opt/jpeg-build/libturbojpeg.a
ht := build/htj2k
# The package version, stamped into every Go binary (apps/paired/version.go).
version := $(shell sed -n 's/.*"version": *"\([^"]*\)".*/\1/p' apps/tv/webos-app/appinfo.json)
stamp := -X main.version=$(version)

.PHONY: all go capture gpu jpeg x264 htj2k wavelet
all: go capture gpu jpeg x264 htj2k wavelet

go:
	cd apps/paired && CGO_ENABLED=0 go build -mod=readonly -trimpath -ldflags="$(stamp)" -o ../../$(paired)/woscap .
	cd apps/paired && CGO_ENABLED=0 GOARCH=arm64 go build -mod=readonly -trimpath -ldflags="-s -w $(stamp)" -tags tvcontrol -o ../../$(paired)/woscap-control-arm64 .
	cd apps/paired && CGO_ENABLED=0 GOARCH=arm64 go build -mod=readonly -trimpath -ldflags="-s -w $(stamp)" -tags tvworker -o ../../$(paired)/woscap-worker-arm64 .

capture:
	tools/dev/tv-capture.sh

gpu:
	TV_SENDER_ONLY=1 $(diag)/gpu-mpeg2/build-gpu.sh

jpeg: | $(out) $(large)
	$(cc) $(common) -mtune=cortex-a73 $(jpeg_flags) $(jpeg_sources) $(turbo) -o $(out)/jpeg-shared
	$(cc) $(common) -mtune=cortex-a73 $(dimensions) $(jpeg_flags) $(jpeg_sources) $(turbo) -o $(large)/jpeg-1440p
	$(cc) -O2 -Wall -Wextra -Werror -static -pthread $(audio)/pcm-sender.c -o $(out)/pcm-sender

x264_cmd = $(cc) $(common) -I$(ff) -I$(diag)/jpeg-tiles $(diag)/x264-shared/encoder.c \
    -Wl,--start-group $(foreach lib,avformat avcodec swresample swscale avutil,$(ff)/lib$(lib)/lib$(lib).a) \
    -lx264 -Wl,--end-group -lm -ldl -pthread
x264: | $(out) $(large)
	$(x264_cmd) -o $(out)/x264-shared
	$(x264_cmd) $(dimensions) -o $(large)/x264-shared

htj2k: | $(out) $(ht)
	cd $(ht) && $(cc) $(common) -mcpu=cortex-a73 -DWOSCAP_HTJ2K_SHARED \
	    $(jpeg_flags) -I$(diag)/htj2k -c $(jpeg_sources)
	$(cxx) $(common) -std=gnu++17 -mcpu=cortex-a73 -I/opt/htj2k/source/core/interface -I$(diag)/jpeg-tiles \
	    $(diag)/htj2k/sender.cpp $(ht)/{main,direct-mjpeg,tile-sender}.o /opt/htj2k-build/libopenhtj2k.a $(turbo) -o $(out)/htj2k-shared

wavelet:
	mkdir -p build/pw-hybrid
	python3 $(diag)/pyrowave-hybrid/shader.py third_party/pyrowave/shaders 53 > build/pw-hybrid/dwt53.comp
	glslangValidator -V --target-env vulkan1.1 -DFP16=1 -DPRECISION=0 -Ithird_party/pyrowave/shaders \
	    build/pw-hybrid/dwt53.comp -o build/pw-hybrid/dwt53.spv
	bash $(diag)/pyrowave-hybrid/build-live.sh --tv-only

$(out) $(large) $(ht):
	mkdir -p $@
