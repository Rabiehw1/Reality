// SPDX-License-Identifier: MIT
// Windows diagnostic. Does not open a playback endpoint or change a display.
#define SDL_MAIN_HANDLED
#include "../shared/tv_pad.h"
#include "../shared/tv_sound.h"
#include "../shared/private_display.h"
#include <cstdio>
#include <vector>
int main() {
    SDL_SetMainReady();
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS,"1");
    if (SDL_Init(SDL_INIT_GAMECONTROLLER | SDL_INIT_TIMER)) return 1;
    SetEnvironmentVariableW(L"ARCADIA_PRIVATE_TV", L"1");
    MONITORINFOEXW info{};
    printf("private monitor ready=%d\n", private_tv::locate(info));
    int remote = 0;
    for(int i=0;i<SDL_NumJoysticks();++i) {
        printf("pad %d accepted=%d\n", i, tv_pad::allow(i));
        if (tv_pad::allow(i)) ++remote;
    }
    tv_pcm::sink source;
    tv_pcm::channel receiver;
    if (!source.start(32000) || !receiver.open(GetCurrentProcessId(),false)) return 2;
    std::vector<int16_t> pcm(6400);
    for(unsigned i=0;i<pcm.size();i+=2) { pcm[i]=16000;pcm[i+1]=-8000; }
    if(!source.put(pcm.data(),int(pcm.size()*2))) return 3;
    float samples[960]{};
    unsigned n=0;
    for(int i=0;i<50 && !n;++i) {
        SDL_Delay(10);
        n=receiver.receive(samples,480,2);
    }
    source.stop();
    printf("received %u frames L=%f R=%f audio initialized=%u\n", n,samples[200],samples[201],SDL_WasInit(SDL_INIT_AUDIO));
    if(n<=100||samples[200]<0.45f||samples[201]>-0.2f||SDL_WasInit(SDL_INIT_AUDIO)) return 4;
    SDL_Quit();
    return remote>1?5:0;
}
