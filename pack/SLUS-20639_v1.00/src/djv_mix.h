/* djv_mix.h - what the sound hardware does with the driver's packets: 48 ADPCM voices over the game's own mix. */
#pragma once
#include <stdint.h>
void djv_mix_start(void);
void djv_mix_upload(uint32_t addr, const uint8_t *from, uint32_t bytes);   /* into sound memory */
void djv_mix_packet(const uint8_t *p, uint32_t size);                      /* the game's packet for one beat */
void djv_mix_report(uint32_t *w68);                                        /* the driver's 272 bytes for the game */
uint64_t djv_mix_beat(uint64_t cycles);                                    /* time to the next beat */
void djv_mix_log(void);
