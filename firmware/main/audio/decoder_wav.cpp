/**
 * FAKE_POD_NANO WAV 音频解码器实现
 */

#include "decoder_wav.h"
#include "esp_log.h"
#include <stdlib.h>
#include <string.h>

static const char *TAG = "WAV_DEC";

#pragma pack(push, 1)
typedef struct {
    char riff_id[4];        /* "RIFF" */
    uint32_t riff_size;
    char wave_id[4];        /* "WAVE" */
} riff_header_t;

typedef struct {
    char chunk_id[4];
    uint32_t chunk_size;
} chunk_header_t;

typedef struct {
    uint16_t audio_format;    /* 1 = PCM */
    uint16_t num_channels;
    uint32_t sample_rate;
    uint32_t byte_rate;
    uint16_t block_align;
    uint16_t bits_per_sample;
} fmt_chunk_t;
#pragma pack(pop)

WavDecoder::WavDecoder()
    : m_file(NULL), m_pack(NULL), m_data_offset(0), m_data_size(0), m_bytes_read(0), m_bytes_per_sec(0)
{
    memset(&m_info, 0, sizeof(m_info));
    m_info.type = DECODER_TYPE_WAV;
}

WavDecoder::~WavDecoder()
{
    close();
}

bool WavDecoder::open(FILE *file)
{
    if (!file) return false;
    m_file = file;
    fseek(m_file, 0, SEEK_SET);

    riff_header_t riff;
    if (fread(&riff, 1, sizeof(riff), m_file) != sizeof(riff)) {
        return false;
    }
    if (memcmp(riff.riff_id, "RIFF", 4) != 0 || memcmp(riff.wave_id, "WAVE", 4) != 0) {
        return false;
    }

    bool has_fmt = false, has_data = false;
    fmt_chunk_t fmt = {};

    /* 逐 chunk 查找 fmt 和 data */
    while (!feof(m_file)) {
        chunk_header_t ch;
        if (fread(&ch, 1, sizeof(ch), m_file) != sizeof(ch)) break;

        if (memcmp(ch.chunk_id, "fmt ", 4) == 0) {
            size_t read_sz = sizeof(fmt);
            if (ch.chunk_size < read_sz || fread(&fmt, 1, read_sz, m_file) != read_sz) return false;
            // High-rate integer WAVs are often WAVE_FORMAT_EXTENSIBLE. Only accept PCM.
            if (fmt.audio_format == 0xFFFE) {
                static const uint8_t pcm_guid[] = {
                    1, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71
                };
                uint8_t ext[24];
                read_sz += sizeof(ext);
                if (ch.chunk_size < read_sz || fread(ext, 1, sizeof(ext), m_file) != sizeof(ext) ||
                    (ext[0] | (ext[1] << 8)) < 22 || memcmp(ext + 8, pcm_guid, sizeof(pcm_guid))) return false;
                fmt.audio_format = 1;
            }
            if (ch.chunk_size > read_sz) {
                fseek(m_file, ch.chunk_size - read_sz, SEEK_CUR);
            }
            has_fmt = true;
        } else if (memcmp(ch.chunk_id, "data", 4) == 0) {
            m_data_offset = ftell(m_file);
            m_data_size = ch.chunk_size;
            has_data = true;
            break; /* 找到了 data 区，后续直接读取数据 */
        } else {
            /* 跳过未知 chunk */
            if (fseek(m_file, ch.chunk_size, SEEK_CUR)) return false;
        }
        if ((ch.chunk_size & 1) && fseek(m_file, 1, SEEK_CUR)) return false;
    }

    if (!has_fmt || !has_data || fmt.audio_format != 1 /* PCM */) {
        ESP_LOGE(TAG, "非标准未压缩 PCM WAV 格式");
        return false;
    }
    if (fmt.bits_per_sample != 16 && fmt.bits_per_sample != 24 && fmt.bits_per_sample != 32) {
        ESP_LOGE(TAG, "WAV 位宽 %u 不能直接送进 I2S", fmt.bits_per_sample);
        return false;
    }
    if (fmt.num_channels == 0 || fmt.num_channels > 2) {
        ESP_LOGE(TAG, "WAV 声道数 %u 不支持", fmt.num_channels);
        return false;
    }

    if (fmt.block_align != fmt.num_channels * (fmt.bits_per_sample / 8) || !fmt.sample_rate) return false;
    m_info.fmt.sample_rate = fmt.sample_rate;
    m_info.fmt.bits_per_sample = (uint8_t)fmt.bits_per_sample;
    m_info.fmt.channels = (uint8_t)fmt.num_channels;
    if (fmt.bits_per_sample == 24) {
        m_pack = (uint8_t *)malloc(4096);
        if (!m_pack) return false;
    }
    m_bytes_per_sec = fmt.byte_rate;
    m_info.bit_rate = fmt.byte_rate * 8 / 1000;
    m_info.total_time_sec = m_bytes_per_sec ? (m_data_size / m_bytes_per_sec) : 0;
    m_bytes_read = 0;

    ESP_LOGI(TAG, "成功打开 WAV: %lu Hz, %d bit, %d 声道, 时长: %lu 秒",
             (unsigned long)m_info.fmt.sample_rate, m_info.fmt.bits_per_sample,
             m_info.fmt.channels, (unsigned long)m_info.total_time_sec);

    return true;
}

const audio_track_info_t* WavDecoder::get_info() const
{
    return &m_info;
}

bool WavDecoder::decode_frame(void *pcm_out, size_t max_bytes, size_t *out_bytes)
{
    if (!m_file || m_bytes_read >= m_data_size) {
        if (out_bytes) *out_bytes = 0;
        return false;
    }

    /* 24-bit WAV 是每样本 3 字节。I2S 要 4 字节且左对齐，不能原样塞进去。 */
    if (m_info.fmt.bits_per_sample == 24) {
        size_t channels = m_info.fmt.channels;
        size_t in_frame = channels * 3;
        size_t out_frame = channels * 4;
        size_t max_in = max_bytes / out_frame * in_frame;
        if (max_in > 4096) max_in = 4096 / in_frame * in_frame;
        size_t remain = m_data_size - m_bytes_read;
        if (max_in > remain) max_in = remain / in_frame * in_frame;
        if (max_in == 0) {
            if (out_bytes) *out_bytes = 0;
            return false;
        }

        size_t n = fread(m_pack, 1, max_in, m_file);
        n = n / in_frame * in_frame;
        int32_t *dst = (int32_t *)pcm_out;
        for (size_t i = 0; i + 2 < n; i += 3) {
            uint32_t packed = (uint32_t)m_pack[i]
                            | ((uint32_t)m_pack[i + 1] << 8)
                            | ((uint32_t)m_pack[i + 2] << 16);
            *dst++ = (int32_t)(packed << 8);
        }
        m_bytes_read += n;
        if (out_bytes) *out_bytes = (n / 3) * 4;
        if (m_bytes_per_sec) m_info.current_time_sec = m_bytes_read / m_bytes_per_sec;
        return n > 0;
    }

    size_t frame = m_info.fmt.channels * (m_info.fmt.bits_per_sample / 8);
    size_t to_read = m_data_size - m_bytes_read;
    if (to_read > max_bytes) to_read = max_bytes;
    if (frame) to_read -= to_read % frame;

    size_t r = fread(pcm_out, 1, to_read, m_file);
    if (frame) r -= r % frame;
    m_bytes_read += r;
    if (out_bytes) *out_bytes = r;

    if (m_bytes_per_sec) {
        m_info.current_time_sec = m_bytes_read / m_bytes_per_sec;
    }
    return (r > 0);
}

bool WavDecoder::seek(uint32_t target_sec)
{
    if (!m_file || !m_bytes_per_sec) return false;

    uint32_t target_offset = target_sec * m_bytes_per_sec;
    if (target_offset > m_data_size) target_offset = m_data_size;
    uint32_t frame = m_info.fmt.channels * (m_info.fmt.bits_per_sample == 24 ? 3 : m_info.fmt.bits_per_sample / 8);
    if (frame) target_offset -= target_offset % frame;

    fseek(m_file, m_data_offset + target_offset, SEEK_SET);
    m_bytes_read = target_offset;
    m_info.current_time_sec = target_sec;
    return true;
}

void WavDecoder::close()
{
    if (m_pack) {
        free(m_pack);
        m_pack = NULL;
    }
    m_file = NULL;
    m_bytes_read = 0;
}
