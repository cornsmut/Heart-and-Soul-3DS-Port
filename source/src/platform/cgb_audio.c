#include "global.h"
#include "cgb_audio.h"
#include "cgb_tables.h"

struct AudioCGB gb;
float soundChannelPos[4];
const s16 *PU1Table;
const s16 *PU2Table;
u32 apuFrame;
u8 apuCycle;
u32 sampleRate;
u16 lfsrMax[2];
float ch4Samples;

void cgb_audio_init(u32 rate){
    gb.ch1Freq = 0;
    gb.ch1SweepCounter = 0;
    gb.ch1SweepCounterI = 0;
    gb.ch1SweepDir = 0;
    gb.ch1SweepShift = 0;
    for (u8 ch = 0; ch < 4; ch++){
        gb.Vol[ch] = 0;
        gb.VolI[ch] = 0;
        gb.Len[ch] = 0;
        gb.LenI[ch] = 0;
        gb.LenOn[ch] = 0;
        gb.EnvCounter[ch] = 0;
        gb.EnvCounterI[ch] = 0;
        gb.EnvDir[ch] = 0;
        gb.DAC[ch] = 0;
        soundChannelPos[ch] = 0;
    }
    soundChannelPos[1] = 1;
    PU1Table = PU0;
    PU2Table = PU0;
    sampleRate = rate;
    // All bits set, as a trigger leaves the hardware's LFSR (hns713).
    gb.ch4LFSR[0] = 0xFFFF;
    gb.ch4LFSR[1] = 0xFF;
    lfsrMax[0] = 0x8000;
    lfsrMax[1] = 0x80;
    ch4Samples = 0.0f;
}


void cgb_set_sweep(u8 sweep){
    gb.ch1SweepDir = (sweep & 0x08) >> 3;
    gb.ch1SweepCounter = gb.ch1SweepCounterI = (sweep & 0x70) >> 4;
    gb.ch1SweepShift = (sweep & 0x07);
}


void cgb_set_wavram(){
    for(u8 wavi = 0; wavi < 0x10; wavi++){
        gb.WAVRAM[(wavi << 1)] = (((*(REG_ADDR_WAVE_RAM0 + wavi)) & 0xF0) >> 4) / 7.5f - 1.0f;
        gb.WAVRAM[(wavi << 1) + 1] = (((*(REG_ADDR_WAVE_RAM0 + wavi)) & 0x0F)) / 7.5f - 1.0f;
    }
}


void cgb_toggle_length(u8 channel, bool8 state){
    gb.LenOn[channel] = state;
}


void cgb_set_length(u8 channel, u8 length){
    gb.Len[channel] = gb.LenI[channel] = length;
}


void cgb_set_envelope(u8 channel, u8 envelope){
    if(channel == 2){
        switch((envelope & 0xE0)){
            case 0x00:  // mute
                gb.Vol[2] = gb.VolI[2] = 0;
            break;
            case 0x20:  // full
                gb.Vol[2] = gb.VolI[2] = 4;
            break;
            case 0x40:  // half
                gb.Vol[2] = gb.VolI[2] = 2;
            break;
            case 0x60:  // quarter
                gb.Vol[2] = gb.VolI[2] = 1;
            break;
            case 0x80:  // 3 quarters
                gb.Vol[2] = gb.VolI[2] = 3;
            break;
        }
    }else{
        gb.DAC[channel] = (envelope & 0xF8) > 0;
        gb.Vol[channel] = gb.VolI[channel] = (envelope & 0xF0) >> 4;
        gb.EnvDir[channel] = (envelope & 0x08) >> 3;
        gb.EnvCounter[channel] = gb.EnvCounterI[channel] = (envelope & 0x07);
    }
}


void cgb_trigger_note(u8 channel){
    // A trigger turns the channel's status bit back on, as the hardware does;
    // the length counter (above) is what clears it.
    REG_NR52 |= (1 << channel);
    gb.Vol[channel] = gb.VolI[channel];
    gb.Len[channel] = gb.LenI[channel];
    if(channel != 2) gb.EnvCounter[channel] = gb.EnvCounterI[channel];
    if(channel == 3) {
        gb.ch4LFSR[0] = 0xFFFF;
        gb.ch4LFSR[1] = 0xFF;
    }
}


void cgb_audio_generate(u16 samplesPerFrame){
    float *outBuffer = gb.outBuffer;
    switch(REG_NR11 & 0xC0){
        case 0x00:
            PU1Table = PU0;
        break;
        case 0x40:
            PU1Table = PU1;
        break;
        case 0x80:
            PU1Table = PU2;
        break;
        case 0xC0:
            PU1Table = PU3;
        break;
    }

    switch(REG_NR21 & 0xC0){
        case 0x00:
            PU2Table = PU0;
        break;
        case 0x40:
            PU2Table = PU1;
        break;
        case 0x80:
            PU2Table = PU2;
        break;
        case 0xC0:
            PU2Table = PU3;
        break;
    }

    float volL = (((REG_NR50 >> 4) & 7) + 1) / 8.0f;
    float volR = ((REG_NR50 & 7) + 1) / 8.0f;
    /* hns743 (Fable 12-03 21:50): with the chip off or all four channels
     * off the frame is silence; the frame sequencer's clock still moves on,
     * so its steps fall where they would have. */
    if(!(REG_NR52 & 0x80) || !(REG_NR52 & 0x0F)){
        u32 total = apuFrame + 512u * samplesPerFrame;

        apuCycle += total / sampleRate;
        apuFrame = total % sampleRate;
        for (u16 i = 0; i < samplesPerFrame; i++, outBuffer+=2)
            outBuffer[0] = outBuffer[1] = 0.0f;
        return;
    }
    /* hns743: the three channels' steps, worked out once and again after
     * each 512 Hz step (the sweep may move channel 1), not every sample. */
    float step0 = freqTable[REG_SOUND1CNT_X & 0x7FF] / (sampleRate / 32);
    float step1 = freqTable[REG_SOUND2CNT_H & 0x7FF] / (sampleRate / 32);
    float step2 = freqTable[REG_SOUND3CNT_X & 0x7FF] / (sampleRate / 32);
    for (u16 i = 0; i < samplesPerFrame; i++, outBuffer+=2) {
        apuFrame += 512;
        if(apuFrame >= sampleRate){
            apuFrame -= sampleRate;
            apuCycle++;

            if((apuCycle & 1) == 0){  // Length
                for(u8 ch = 0; ch < 4; ch++){
                    if(gb.Len[ch]){
                        if(--gb.Len[ch] == 0 && gb.LenOn[ch]){
                            REG_NR52 &= (0xFF ^ (1 << ch));
                        }
                    }
                }
            }

            if((apuCycle & 7) == 7){  // Envelope
                for(u8 ch = 0; ch < 4; ch++){
                    if(ch == 2) continue;  // Skip wave channel
                    if(gb.EnvCounter[ch]){
                        if(--gb.EnvCounter[ch] == 0){
                            if(gb.Vol[ch] && !gb.EnvDir[ch]){
                                gb.Vol[ch]--;
                                gb.EnvCounter[ch] = gb.EnvCounterI[ch];
                            }else if(gb.Vol[ch] < 0x0F && gb.EnvDir[ch]){
                                gb.Vol[ch]++;
                                gb.EnvCounter[ch] = gb.EnvCounterI[ch];
                            }
                        }
                    }
                }
            }

            if((apuCycle & 3) == 2){  // Sweep
                // hns714: the sweep follows NR10 as it is now, as the hardware's
                // does. It used the values last passed to cgb_set_sweep, so a
                // sweep set by an m4a sound (e.g. 0x26, up) kept running after the
                // GBS engine wrote NR10 = 0 (ClearCGBChannel): every channel-1
                // note of the Game Boy music then slid up until it cut out.
                u8 nr10 = REG_NR10;
                u8 period = (nr10 >> 4) & 7;
                u8 shift = nr10 & 7;
                if(period && shift){
                    if(gb.ch1SweepCounter == 0 || gb.ch1SweepCounter > period)
                        gb.ch1SweepCounter = period;
                    if(--gb.ch1SweepCounter == 0){
                        gb.ch1Freq = REG_SOUND1CNT_X & 0x7FF;
                        if(nr10 & 0x08){
                            gb.ch1Freq -= gb.ch1Freq >> shift;
                            if(gb.ch1Freq & 0xF800) gb.ch1Freq = 0;
                        }else{
                            gb.ch1Freq += gb.ch1Freq >> shift;
                            if(gb.ch1Freq & 0xF800){
                                gb.ch1Freq = 0;
                                gb.EnvCounter[0] = 0;
                                gb.Vol[0] = 0;
                            }
                        }
                        REG_NR13 = gb.ch1Freq & 0xFF;
                        REG_NR14 &= 0xF8;
                        REG_NR14 += (gb.ch1Freq >> 8) & 0x07;
                        gb.ch1SweepCounter = period;
                    }
                }
            }
            step0 = freqTable[REG_SOUND1CNT_X & 0x7FF] / (sampleRate / 32);
            step1 = freqTable[REG_SOUND2CNT_H & 0x7FF] / (sampleRate / 32);
            step2 = freqTable[REG_SOUND3CNT_X & 0x7FF] / (sampleRate / 32);
        }
        //Sound generation loop
        soundChannelPos[0] += step0;
        soundChannelPos[1] += step1;
        soundChannelPos[2] += step2;
        while(soundChannelPos[0] >= 32) soundChannelPos[0] -= 32;
        while(soundChannelPos[1] >= 32) soundChannelPos[1] -= 32;
        while(soundChannelPos[2] >= 32) soundChannelPos[2] -= 32;
        float outputL = 0;
        float outputR = 0;
        if(REG_NR52 & 0x80){
            if((gb.DAC[0]) && (REG_NR52 & 0x01)){
                if(REG_NR51 & 0x10) outputL += gb.Vol[0] * PU1Table[(int)(soundChannelPos[0])] / 15.0f;
                if(REG_NR51 & 0x01) outputR += gb.Vol[0] * PU1Table[(int)(soundChannelPos[0])] / 15.0f;
            }
            if((gb.DAC[1]) && (REG_NR52 & 0x02)){
                if(REG_NR51 & 0x20) outputL += gb.Vol[1] * PU2Table[(int)(soundChannelPos[1])] / 15.0f;
                if(REG_NR51 & 0x02) outputR += gb.Vol[1] * PU2Table[(int)(soundChannelPos[1])] / 15.0f;
            }
            if((REG_NR30 & 0x80) && (REG_NR52 & 0x04)){
                if(REG_NR51 & 0x40) outputL += gb.Vol[2] * gb.WAVRAM[(int)(soundChannelPos[2])] / 4.0f;
                if(REG_NR51 & 0x04) outputR += gb.Vol[2] * gb.WAVRAM[(int)(soundChannelPos[2])] / 4.0f;
            }
            if((gb.DAC[3]) && (REG_NR52 & 0x08)){
                bool32 lfsrMode = ((REG_NR43 & 0x08) == 8);
                // hns713: the output sample is the LFSR's level averaged over the
                // sample's time, each bit weighted by how long it is held (was: the
                // bits counted alike, which dulled the noise). ch4Samples is the
                // phase (0-1) of the LFSR clock.
                float step = freqTableNSE[REG_SOUND4CNT_H & 0xFF] / sampleRate;
                float left = 1.0f;
                float sample = 0.0f;
                while(ch4Samples + left * step >= 1.0f){
                    float part = (1.0f - ch4Samples) / step;
                    sample += (gb.ch4LFSR[lfsrMode] & 1) ? part : -part;
                    left -= part;
                    bool8 lfsrCarry = 0;
                    if(gb.ch4LFSR[lfsrMode] & 2) lfsrCarry ^= 1;
                    gb.ch4LFSR[lfsrMode] >>= 1;
                    if(gb.ch4LFSR[lfsrMode] & 2) lfsrCarry ^= 1;
                    if(lfsrCarry) gb.ch4LFSR[lfsrMode] |= lfsrMax[lfsrMode];
                    ch4Samples = 0.0f;
                }
                sample += (gb.ch4LFSR[lfsrMode] & 1) ? left : -left;
                ch4Samples += left * step;
                if(REG_NR51 & 0x80) outputL += gb.Vol[3] * sample / 15.0f;
                if(REG_NR51 & 0x08) outputR += gb.Vol[3] * sample / 15.0f;
            }
        }
        // hns713: NR50's master volume, as the hardware applies it (0-7 = 1/8-8/8
        // a side; bits 4-6 left, 0-2 right, the same sides as NR51's nibbles).
        outBuffer[0] = outputL * volL / 4.0f;
        outBuffer[1] = outputR * volR / 4.0f;
    }
}


float *cgb_get_buffer(){
    return gb.outBuffer;
}
