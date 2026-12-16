package buildinfo

// Version is the package version from apps/tv/webos-app/appinfo.json, set at
// build time with -ldflags "-X woscap/internal/buildinfo.Version=..." by tools/tv-build/Makefile
// and tools/dev/tv.sh. Builds without it report "dev".
var Version = "dev"
