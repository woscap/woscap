#pragma once
#include <stdio.h>

#define INFO(...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)
#define WARN(...) INFO(__VA_ARGS__)
