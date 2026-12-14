/* SPDX-License-Identifier: Apache-2.0 */
/* Keep application fallback behavior independent of the installed kernel. */
#include <assert.h>
#include "of_mixer.h"

static const uint8_t pcm[128];

#ifndef OF_PC
static const uint8_t published[128];
static struct of_services_table services;
const struct of_services_table *_of_svc_ptr = &services;

static const uint8_t *publish(const uint8_t *p, uint32_t n)
{
    assert(p == pcm && n == 64);
    return published;
}

static of_mixer_handle_t allocate(int group, const uint8_t *p, uint32_t n,
                                  uint32_t rate, int priority, int volume)
{
    assert(group == OF_MIXER_GROUP_SFX && p == pcm && n == 64);
    assert(rate == 22050 && priority == 2 && volume == 200);
    return 1;
}

static of_mixer_handle_t immutable(int group, const uint8_t *p, uint32_t n,
                                   uint32_t rate, int priority, int volume)
{
    assert(p == published);
    return allocate(group, pcm, n, rate, priority, volume) + 1;
}
#endif

static of_mixer_handle_t play(void)
{
    const uint8_t *playback = of_mixer_publish_immutable_pcm(pcm, 64);
    return of_mixer_alloc_immutable_for_group_h(OF_MIXER_GROUP_SFX, playback,
                                              64, 22050, 2, 200);
}

int main(void)
{
#ifndef OF_PC
    services.mixer_alloc_for_group_h = allocate;
    services.count = OF_SVC_FIELD_INDEX(mixer_publish_immutable_pcm) + 1;
    assert(play() == 1); /* New table with optional entries absent. */
    services.mixer_publish_immutable_pcm = publish;
    services.mixer_alloc_immutable_for_group_h = immutable;
    assert(play() == 2);
    services.count = OF_SVC_FIELD_INDEX(input_is_docked) + 1;
    assert(play() == 1); /* Older table. Do not read past its last slot. */
    services.count = OF_SVC_FIELD_INDEX(mixer_alloc_for_group_h);
#endif
    assert(of_mixer_publish_immutable_pcm(pcm, 64) == pcm);
    assert(play() == OF_MIXER_HANDLE_INVALID);
    return 0;
}
