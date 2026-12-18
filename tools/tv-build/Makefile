# Builds every shipped part. Runs in the image from Containerfile, through
# tv.sh build-ipk or tv.sh build TARGET..., never with the PC's tools.
# All project sources are recompiled each time; Go caches objects.
SHELL := /bin/bash
.DELETE_ON_ERROR:
diag := $(CURDIR)/tools/diagnostics
out := build/4k30-test/build
large := build/1440p-stream
paired := build/paired
ff := /opt/ffmpeg
cc := aarch64-linux-gnu-gcc
cxx := aarch64-linux-gnu-g++
warnings := @$(CURDIR)/tools/tv-build/warnings.flags
c_flags := -O3 -std=gnu17 $(warnings) -pthread -static
cxx_flags := -O3 -std=gnu++17 $(warnings) -pthread -static
jpeg_workers := $(or $(JPEG_WORKERS),3)
dimensions := -DWOSCAP_RING_WIDTH=2560 -DWOSCAP_RING_HEIGHT=1440
jpeg := $(diag)/jpeg-shared
audio := $(CURDIR)/apps/tv/audio
jpeg_sources := $(jpeg)/main.c $(diag)/direct-mjpeg/direct-mjpeg.c $(diag)/jpeg-tiles/tile-sender.c
jpeg_flags := -DWOSCAP_JPEG_SHARED -DWOSCAP_JPEG_WORKERS=$(jpeg_workers) -I$(jpeg) -I$(audio) \
    -I$(diag)/jpeg-tiles -I$(diag)/direct-mjpeg -I$(diag)/x264-shared -isystem /opt/jpeg -isystem /opt/jpeg-build
turbo := /opt/jpeg-build/libturbojpeg.a
ht := build/htj2k
# Programs for TVs whose kernel cannot run ARM64 ones (apps/tv/stream/modes.go).
small := $(paired)/arm32
small_cc := $(WEBOS_SDK)/bin/arm-webos-linux-gnueabi-gcc -O3 -std=gnu17 $(warnings) -pthread \
    -march=armv7-a -mfpu=neon -mfloat-abi=softfp -mtune=cortex-a53
# The package version, stamped into every Go binary (apps/internal/buildinfo/version.go).
version := $(shell sed -n 's/.*"version": *"\([^"]*\)".*/\1/p' apps/tv/webos-app/appinfo.json)
stamp := -X woscap/internal/buildinfo.Version=$(version)

.PHONY: all go helper site capture arm32 gpu jpeg x264 htj2k wavelet wasm
ifeq ($(WOSCAP_BUILDER),)
$(error Run this through tools/dev/tv.sh, which uses the pinned build image)
endif
all: go capture arm32 gpu jpeg x264 htj2k wavelet

go: helper
	cd apps && CGO_ENABLED=0 GOARCH=arm64 go build -mod=readonly -trimpath -ldflags="-s -w $(stamp)" -o ../$(paired)/woscap-control-arm64 ./tv/control
	cd apps && CGO_ENABLED=0 GOARCH=arm64 go build -mod=readonly -trimpath -ldflags="-s -w $(stamp)" -o ../$(paired)/woscap-worker-arm64 ./tv/worker

helper:
	cd apps && CGO_ENABLED=0 go build -mod=readonly -trimpath -ldflags="$(stamp)" -o ../$(paired)/woscap ./cli/cmd/woscap

site:
	python3 tools/release/build-site.py

# Checked in, because the Go helper embeds them. tv.sh test wasm compares them.
wasm:
	apps/player/wasm/build.sh
	bash $(diag)/pyrowave-hybrid/browser/build.sh apps/player/web/pyro.wasm

capture:
	tools/dev/tv-capture.sh

arm32: | $(small)
	cd apps && for name in control worker; do \
	    CGO_ENABLED=0 GOARCH=arm GOARM=7 go build -mod=readonly -trimpath -ldflags="-s -w $(stamp)" \
	        -o ../$(small)/woscap-$$name ./tv/$$name || exit 1; done
	$(small_cc) $(subst /opt/jpeg-build,/opt/jpeg-arm32,$(jpeg_flags)) $(jpeg_sources) /opt/jpeg-arm32/libturbojpeg.a \
	    -lm -lrt -o $(small)/jpeg-shared
	$(small_cc) $(audio)/pcm-sender.c -o $(small)/pcm-sender

gpu:
	TV_SENDER_ONLY=1 $(diag)/gpu-mpeg2/build-gpu.sh

jpeg: | $(out) $(large)
	$(cc) $(c_flags) -mtune=cortex-a73 $(jpeg_flags) $(jpeg_sources) $(turbo) -o $(out)/jpeg-shared
	$(cc) $(c_flags) -mtune=cortex-a73 $(dimensions) $(jpeg_flags) $(jpeg_sources) $(turbo) -o $(large)/jpeg-1440p
	$(cc) -O2 -std=gnu17 $(warnings) -static -pthread $(audio)/pcm-sender.c -o $(out)/pcm-sender

x264_cmd = $(cc) $(c_flags) -isystem $(ff) -isystem /opt/x264/include -I$(diag)/jpeg-tiles $(diag)/x264-shared/encoder.c \
    -Wl,--start-group $(foreach lib,avformat avcodec swresample swscale avutil,$(ff)/lib$(lib)/lib$(lib).a) \
    /opt/x264/lib/libx264.a -Wl,--end-group -lm -ldl -pthread
x264: | $(out) $(large)
	$(x264_cmd) -o $(out)/x264-shared
	$(x264_cmd) $(dimensions) -o $(large)/x264-shared

htj2k: | $(out) $(ht)
	cd $(ht) && $(cc) $(c_flags) -mcpu=cortex-a73 -DWOSCAP_HTJ2K_SHARED \
	    $(jpeg_flags) -I$(diag)/htj2k -c $(jpeg_sources)
	$(cxx) $(cxx_flags) -mcpu=cortex-a73 -isystem /opt/htj2k/source/core/interface -I$(diag)/jpeg-tiles \
	    $(diag)/htj2k/sender.cpp $(ht)/{main,direct-mjpeg,tile-sender}.o /opt/htj2k-build/libopenhtj2k.a $(turbo) -o $(out)/htj2k-shared

wavelet:
	bash $(diag)/pyrowave-hybrid/build.sh --package

$(out) $(large) $(ht) $(small):
	mkdir -p $@
