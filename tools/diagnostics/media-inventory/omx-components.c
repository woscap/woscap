#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        fprintf(stderr, "%s\n", dlerror());
        return 1;
    }
    uint32_t (*init)(void) = dlsym(lib, "OMX_Init");
    uint32_t (*deinit)(void) = dlsym(lib, "OMX_Deinit");
    uint32_t (*enumerate)(char *, uint32_t, uint32_t) = dlsym(lib, "OMX_ComponentNameEnum");
    uint32_t (*roles)(char *, uint32_t *, unsigned char **) = dlsym(lib, "OMX_GetRolesOfComponent");
    if (!init || !deinit || !enumerate)
        return 1;
    uint32_t status = init();
    if (status) {
        fprintf(stderr, "OMX_Init returned 0x%08x\n", status);
        return 1;
    }
    for (uint32_t i = 0; i < 256; ++i) {
        char name[128] = {0};
        status = enumerate(name, sizeof(name), i);
        if (status)
            break;
        printf("%s", name);
        uint32_t count = 0;
        if (roles && !roles(name, &count, NULL) && count && count <= 32) {
            unsigned char storage[32][128] = {{0}};
            unsigned char *list[32];
            for (uint32_t j = 0; j < count; ++j)
                list[j] = storage[j];
            if (!roles(name, &count, list) && count <= 32)
                for (uint32_t j = 0; j < count; ++j)
                    printf(" %s", list[j]);
        }
        putchar('\n');
    }
    printf("OMX enumeration end 0x%08x\n", status);
    deinit();
    dlclose(lib);
    return status != 0x8000100e;
}
