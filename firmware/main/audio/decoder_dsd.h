// DSF DSD64/128 -> 24-bit DoP in 32-bit stereo I2S slots.
#pragma once

#include "decoder_base.h"

class DsdDecoder : public AudioDecoder {
public:
    DsdDecoder();
    virtual ~DsdDecoder();

    virtual bool open(FILE *file) override;
    virtual const audio_track_info_t* get_info() const override;
    virtual bool decode_frame(void *pcm_out, size_t max_bytes, size_t *out_bytes) override;
    virtual bool seek(uint32_t target_sec) override;
    virtual void close() override;

private:
    FILE *m_file = nullptr;
    audio_track_info_t m_info{};
    long m_data_offset = 0;
    uint32_t m_channel_num = 0;
    uint64_t m_frames = 0;
    uint64_t m_position = 0;
    uint8_t *m_block = nullptr;
    uint32_t m_block_idx = 0;
    bool m_lsb_first = false;

    bool load_next_blocks();
};
