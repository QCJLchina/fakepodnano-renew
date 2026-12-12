/**
 * FAKE_POD_NANO DSD (DoP) 解码器实现
 */

#include "decoder_dsd.h"
#include "esp_log.h"
#include <string.h>
#include <stdlib.h>
#include <limits.h>

static const char *TAG = "DSD_DEC";

#pragma pack(push, 1)
typedef struct {
    char header_id[4];      /* "DSD " */
    uint64_t chunk_size;    /* 28 */
    uint64_t file_size;
    uint64_t metadata_offset;
} dsf_header_t;

typedef struct {
    char chunk_id[4];       /* "fmt " */
    uint64_t chunk_size;    /* 52 */
    uint32_t format_version;
    uint32_t format_id;     /* 0: DSD raw */
    uint32_t channel_type;  /* 1: mono, 2: stereo */
    uint32_t channel_num;   /* 1 or 2 */
    uint32_t sampling_frequency; /* 2822400 for DSD64 */
    uint32_t bits_per_sample;    /* 1 */
    uint64_t sample_count;
    uint32_t block_size_per_channel; /* 4096 */
    uint32_t reserved;
} dsf_fmt_chunk_t;

typedef struct {
    char chunk_id[4];       /* "data" */
    uint64_t chunk_size;
} dsf_data_chunk_t;
#pragma pack(pop)

static constexpr unsigned BLOCK_BYTES = 4096;
static constexpr unsigned FRAMES_PER_BLOCK = BLOCK_BYTES / 2;

DsdDecoder::DsdDecoder()
{
    m_info.type = DECODER_TYPE_DSD_DSF;
    m_info.is_dop_dsd = true;
}

DsdDecoder::~DsdDecoder()
{
    close();
}

static uint8_t reverse_bits(uint8_t x)
{
    x = ((x & 0x55) << 1) | ((x >> 1) & 0x55);
    x = ((x & 0x33) << 2) | ((x >> 2) & 0x33);
    return (x << 4) | (x >> 4);
}

bool DsdDecoder::load_next_blocks()
{
    const size_t bytes = BLOCK_BYTES * m_channel_num;
    if (fread(m_block, 1, bytes, m_file) != bytes) {
        ESP_LOGE(TAG, "Truncated DSF block");
        return false;
    }
    // DSF type 1 stores the oldest sample in bit 0. DoP transmits it first.
    if (m_lsb_first) {
        for (size_t i = 0; i < bytes; ++i) m_block[i] = reverse_bits(m_block[i]);
    }
    m_block_idx = 0;
    return true;
}

bool DsdDecoder::open(FILE *file)
{
    close();
    if (!file || fseek(file, 0, SEEK_SET)) return false;
    dsf_header_t dsf;
    dsf_fmt_chunk_t fmt;
    dsf_data_chunk_t data;
    if (fread(&dsf, sizeof(dsf), 1, file) != 1 || memcmp(dsf.header_id, "DSD ", 4) ||
        dsf.chunk_size != sizeof(dsf) ||
        fread(&fmt, sizeof(fmt), 1, file) != 1 || memcmp(fmt.chunk_id, "fmt ", 4) ||
        fmt.chunk_size != sizeof(fmt) || fmt.format_version != 1 || fmt.format_id != 0 ||
        fread(&data, sizeof(data), 1, file) != 1 || memcmp(data.chunk_id, "data", 4)) return false;

    if ((fmt.sampling_frequency != 2822400 && fmt.sampling_frequency != 5644800) ||
        (fmt.channel_num != 1 && fmt.channel_num != 2) ||
        (fmt.bits_per_sample != 1 && fmt.bits_per_sample != 8) ||
        fmt.block_size_per_channel != BLOCK_BYTES || fmt.sample_count < 16) {
        ESP_LOGE(TAG, "Expected mono/stereo DSF DSD64 or DSD128");
        return false;
    }
    m_data_offset = ftell(file);
    if (m_data_offset < 0 || fseek(file, 0, SEEK_END)) return false;
    const long end = ftell(file);
    if (end < m_data_offset || data.chunk_size < sizeof(data) ||
        data.chunk_size - sizeof(data) > (uint64_t)(end - m_data_offset)) return false;
    const uint64_t groups = (fmt.sample_count - 1) / (BLOCK_BYTES * 8) + 1;
    if (groups > (data.chunk_size - sizeof(data)) / (BLOCK_BYTES * fmt.channel_num)) return false;
    if (fseek(file, m_data_offset, SEEK_SET)) return false;

    m_channel_num = fmt.channel_num;
    m_lsb_first = fmt.bits_per_sample == 1;
    m_block = (uint8_t *)malloc(BLOCK_BYTES * m_channel_num);
    if (!m_block) return false;
    m_file = file;
    m_frames = fmt.sample_count / 16;
    m_position = 0;
    m_block_idx = BLOCK_BYTES;
    m_info.fmt.sample_rate = fmt.sampling_frequency / 16;
    m_info.fmt.bits_per_sample = 24;
    m_info.fmt.channels = 2;
    m_info.bit_rate = fmt.sampling_frequency * m_channel_num / 1000;
    m_info.total_time_sec = fmt.sample_count / fmt.sampling_frequency;
    m_info.current_time_sec = 0;
    return true;
}

const audio_track_info_t* DsdDecoder::get_info() const
{
    return &m_info;
}

bool DsdDecoder::decode_frame(void *pcm_out, size_t max_bytes, size_t *out_bytes)
{
    if (out_bytes) *out_bytes = 0;
    if (!m_file || !pcm_out || m_position >= m_frames) return false;
    auto *dst = static_cast<uint32_t *>(pcm_out);
    const uint8_t *right = m_channel_num == 2 ? m_block + BLOCK_BYTES : m_block;
    size_t count = 0;
    while (count < max_bytes / 8 && m_position < m_frames) {
        if (m_block_idx == BLOCK_BYTES && !load_next_blocks()) break;
        // Both channels carry the same marker, then 16 DSD bits, then 8 pad bits.
        const uint32_t marker = (m_position & 1) ? 0xFA000000u : 0x05000000u;
        const unsigned i = m_block_idx;
        *dst++ = marker | (m_block[i] << 16) | (m_block[i + 1] << 8);
        *dst++ = marker | (right[i] << 16) | (right[i + 1] << 8);
        m_block_idx += 2;
        ++m_position;
        ++count;
    }
    if (out_bytes) *out_bytes = count * 8;
    m_info.current_time_sec = m_position / m_info.fmt.sample_rate;
    return count > 0;
}

bool DsdDecoder::seek(uint32_t target_sec)
{
    if (!m_file) return false;
    uint64_t frame = (uint64_t)target_sec * m_info.fmt.sample_rate;
    if (frame > m_frames) frame = m_frames;
    const uint64_t group = frame / FRAMES_PER_BLOCK;
    const uint64_t offset = m_data_offset + group * BLOCK_BYTES * m_channel_num;
    if (offset > LONG_MAX || fseek(m_file, (long)offset, SEEK_SET)) return false;
    m_block_idx = BLOCK_BYTES;
    if (frame < m_frames && frame % FRAMES_PER_BLOCK) {
        if (!load_next_blocks()) return false;
        m_block_idx = (frame % FRAMES_PER_BLOCK) * 2;
    }
    m_position = frame;
    m_info.current_time_sec = frame / m_info.fmt.sample_rate;
    return true;
}

void DsdDecoder::close()
{
    free(m_block);
    m_block = nullptr;
    m_file = nullptr;
}
