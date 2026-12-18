// Run with the guest's ARM32 loader. No device is opened by the probe.
#include <dlfcn.h>
#include <stddef.h>
#include <stdio.h>

struct library {
    const char *role;
    const char *names[5];
    const char *symbols[4];
};

static const struct library libraries[] = {
    {"HDMI capture", {"libvtcapture.so.1", "libvtcapture.so"},
     {"vtCapture_init", "vtCapture_preprocess", "vtCapture_currentCaptureBuffInfo"}},
    {"Legacy HDMI capture", {"libdile_vt.so.0", "libdile_vt.so"},
     {"DILE_VT_Create", "DILE_VT_Start", "DILE_VT_GetCurrentVideoFrameBufferProperty"}},
    {"UI capture", {"libhalgal.so.1", "libhalgal.so.0", "libhalgal.so.2", "libhalgal.so"},
     {"HAL_GAL_CreateSurface", "HAL_GAL_CaptureFrameBuffer"}},
    {"Legacy UI capture", {"libgm.so.1", "libgm.so"},
     {"GM_CreateSurface", "GM_CaptureGraphicScreen"}},
    {"ALSA", {"libasound.so.2"}, {"snd_pcm_open", "snd_pcm_readi"}},
    {"PulseAudio", {"libpulse.so.0"}, {"pa_stream_connect_record"}},
    {"Legacy vendor PCM", {"libdile_audio_pcm.so.1", "libdile_audio_pcm.so"},
     {"DILE_AUDIO_PCM_RegSendPCMCallback", "DILE_AUDIO_PCM_StartUpload", "DILE_AUDIO_PCM_StopUpload"}},
};

static void inspect(const struct library *library)
{
    for (size_t i = 0; library->names[i]; ++i) {
        const char *name = library->names[i];
        void *handle = dlopen(name, RTLD_NOW | RTLD_LOCAL);
        if (!handle) {
            printf("%s: %s: unavailable: %s\n", library->role, name, dlerror());
            continue;
        }
        printf("%s: %s: loaded\n", library->role, name);
        for (size_t j = 0; library->symbols[j]; ++j) {
            const char *symbol = library->symbols[j];
            printf("  %s: %s\n", symbol, dlsym(handle, symbol) ? "present" : "missing");
        }
        dlclose(handle);
        return;
    }
}

int main(void)
{
    for (size_t i = 0; i < sizeof(libraries) / sizeof(libraries[0]); ++i)
        inspect(&libraries[i]);
    return 0;
}
