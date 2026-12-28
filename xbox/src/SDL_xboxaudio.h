/*
  Original Xbox Audio Driver for Simple DirectMedia Layer
  (based on SDL_naclaudio.h)
  Copyright (C) 1997-2019 Sam Lantinga <slouken@libsdl.org>
  Copyright (C) 2020 Jannik Vogel

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
*/
/* OpenJPB adaptation: eight DMA buffers instead of the nxdk default two. */

#include "SDL_internal.h"

#ifndef SDL_xboxaudio_h_
#define SDL_xboxaudio_h_

#include "SDL_audio.h"
#include "SDL_sysaudio.h"

#define _THIS  SDL_AudioDevice *_this

/* OpenJPB: four 128-frame buffers. Every buffer is queued to the AC97
   before any new mix reaches it, so the queue length is the output delay:
   4 x 128 / 48000 = 11 ms (eight 1024-frame buffers held effects ~171 ms
   behind the picture). The polling thread in audio.c runs time-critical.
   XEMU fetches in bursts larger than that and ran dry ~77 times a second,
   so audio_dma.c lengthens the queue, up to BUFFER_POOL - 1 buffers, only
   while the engine keeps halting for want of data. */
#define BUFFER_COUNT 4
#define BUFFER_POOL 28 /* below the 32 AC97 descriptors */

typedef struct SDL_PrivateAudioData {
    unsigned char *pool; /* BUFFER_POOL buffers, physically contiguous */
    void* buffers[BUFFER_POOL];
    int next_buffer;
    SDL_sem *playsem;
} SDL_PrivateAudioData;

#endif /* SDL_xboxaudio_h_ */

/* vi: set ts=4 sw=4 expandtab: */
