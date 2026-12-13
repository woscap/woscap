package main

// version is the package version from apps/tv/webos-app/appinfo.json, set at
// build time with -ldflags "-X main.version=..." by tools/tv-build/Makefile
// and tools/dev/tv.sh. Builds without it report "dev".
var version = "dev"
