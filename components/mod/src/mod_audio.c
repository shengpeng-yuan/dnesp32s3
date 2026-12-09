#include "mod_audio.h"
#include "mod_settings.h"
#include "mod_storage.h"
#include "mod_usb.h"
#include "mod_uac.h"

#include "es8388.h"
#include "i2s.h"
#include "xl9555.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "esp_heap_caps.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "ff.h"

#include "mp3dec.h"

#define AUDIO_TAG           "mod_audio"
#define AUDIO_TASK_PRIO     6
#define AUDIO_CHUNK_SIZE    4096
#define AUDIO_MP3_IN_SIZE   (8 * 1024)
#define AUDIO_MP3_MAX_FRAME 1500    /* 单帧最大字节数(1441) + 余量 */
#define AUDIO_REC_RATE      44100
/* 一帧 PCM 最多 = granule 数 * 每 granule 采样数 * 声道数
 * MAX_NSAMP 只是"每声道每 granule"的采样数，必须乘上 MAX_NGRAN  */
#define AUDIO_PCM_SAMPLES   (MAX_NGRAN * MAX_NCHAN * MAX_NSAMP)

typedef enum
{
    CMD_NONE = 0,
    CMD_PLAY,
    CMD_PAUSE_RESUME,
    CMD_STOP,
    CMD_REC_START,
    CMD_REC_STOP,
    CMD_SET_VOLUME,
} audio_cmd_t;

typedef struct
{
    audio_cmd_t cmd;
    char        path[MOD_FILE_PATH_LEN];
    uint8_t     volume;
} audio_msg_t;

typedef struct
{
    mod_audio_state_t state;
    uint8_t           volume;

    char              path[MOD_FILE_PATH_LEN];
    FIL               file;
    bool              file_open;

    uint8_t          *buf;
    uint32_t          played_bytes;
    volatile bool     eof;

    /* WAV 信息 */
    bool              is_mp3;
    uint32_t          data_start;
    uint32_t          data_size;
    uint32_t          byte_rate;
    uint32_t          sample_rate;
    uint16_t          channels;
    uint16_t          bits;
    uint16_t          audio_format;
    uint8_t          *stereo_buf;

    /* MP3 信息 */
    HMP3Decoder       decoder;
    uint8_t          *mp3_in;
    int               mp3_len;
    bool              mp3_eof;
    int16_t          *pcm;
    uint32_t          mp3_samples;
    uint32_t          mp3_total_sec;
    bool              mp3_logged;

    /* 录音信息 */
    uint32_t          rec_bytes;
    char              last_record[MOD_FILE_PATH_LEN];
} audio_ctx_t;

static audio_ctx_t s_ctx;
static QueueHandle_t s_cmd_queue = NULL;
static portMUX_TYPE s_eof_mux = portMUX_INITIALIZER_UNLOCKED;

#pragma pack(push, 1)
typedef struct
{
    uint32_t chunk_id;
    uint32_t chunk_size;
    uint32_t format;
} wav_riff_t;

typedef struct
{
    uint32_t chunk_id;
    uint32_t chunk_size;
    uint16_t audio_format;
    uint16_t num_channels;
    uint32_t sample_rate;
    uint32_t byte_rate;
    uint16_t block_align;
    uint16_t bits_per_sample;
} wav_fmt_t;

typedef struct
{
    uint32_t chunk_id;
    uint32_t chunk_size;
} wav_data_t;

typedef struct
{
    wav_riff_t riff;
    wav_fmt_t  fmt;
    wav_data_t data;
} wav_header_t;
#pragma pack(pop)

static void audio_close_file(void)
{
    if (s_ctx.file_open)
    {
        f_close(&s_ctx.file);
        s_ctx.file_open = false;
    }
}

static void audio_reset_state(void)
{
    audio_close_file();

    if (s_ctx.decoder != NULL)
    {
        MP3FreeDecoder(s_ctx.decoder);
        s_ctx.decoder = NULL;
    }

    s_ctx.state = MOD_AUDIO_IDLE;
    s_ctx.played_bytes = 0;
    s_ctx.data_start = 0;
    s_ctx.data_size = 0;
    s_ctx.byte_rate = 0;
    s_ctx.mp3_len = 0;
    s_ctx.mp3_eof = false;
    s_ctx.mp3_samples = 0;
    s_ctx.mp3_total_sec = 0;
}

void mod_audio_apply_output_route(void)
{
    switch (mod_settings_get()->audio_out)
    {
        case MOD_AUDIO_OUT_HEADPHONE:
            es8388_output_cfg(1, 0);            /* 只开 OUT1（耳机） */
            xl9555_pin_write(SPK_EN_IO, 1);     /* 关喇叭功放 */
            break;

        case MOD_AUDIO_OUT_SPEAKER:
            es8388_output_cfg(0, 1);            /* 只开 OUT2（喇叭功放） */
            xl9555_pin_write(SPK_EN_IO, 0);
            break;

        default:                                /* 两者都输出 */
            es8388_output_cfg(1, 1);
            xl9555_pin_write(SPK_EN_IO, 0);
            break;
    }
}

static void audio_apply_output(void)
{
    uint8_t vol = s_ctx.volume > 30 ? 30 : s_ctx.volume;

    es8388_adda_cfg(1, 0);              /* 开 DAC，关 ADC */
    es8388_hpvol_set(vol);
    es8388_spkvol_set(vol);
    es8388_sai_cfg(0, 3);               /* 飞利浦标准，16bit */
    mod_audio_apply_output_route();
}

static void audio_start_stream(void)
{
    /* 统一按 16bit 输出，24/32bit 源在喂数据时转换成 16bit */
    i2s_trx_stop();
    audio_apply_output();
    es8388_sai_cfg(0, 3);
    i2s_set_samplerate_bits_sample((int)s_ctx.sample_rate, I2S_BITS_PER_SAMPLE_16BIT);
    i2s_trx_start();
}

static bool wav_parse(FIL *file)
{
    uint8_t hdr[12];
    UINT br = 0;
    bool got_fmt = false;

    if (f_read(file, hdr, sizeof(hdr), &br) != FR_OK || br != sizeof(hdr))
    {
        return false;
    }

    if (memcmp(hdr, "RIFF", 4) != 0 || memcmp(hdr + 8, "WAVE", 4) != 0)
    {
        return false;
    }

    while (1)
    {
        uint8_t chunk[8];

        if (f_read(file, chunk, sizeof(chunk), &br) != FR_OK || br != sizeof(chunk))
        {
            return false;
        }

        uint32_t size = (uint32_t)chunk[4] | ((uint32_t)chunk[5] << 8) |
                        ((uint32_t)chunk[6] << 16) | ((uint32_t)chunk[7] << 24);

        if (memcmp(chunk, "fmt ", 4) == 0)
        {
            uint8_t fmt[16];
            UINT want = size < sizeof(fmt) ? size : sizeof(fmt);

            if (f_read(file, fmt, want, &br) != FR_OK || br != want || want < 16)
            {
                return false;
            }

            s_ctx.channels    = (uint16_t)(fmt[2] | (fmt[3] << 8));
            s_ctx.sample_rate = (uint32_t)fmt[4] | ((uint32_t)fmt[5] << 8) |
                                ((uint32_t)fmt[6] << 16) | ((uint32_t)fmt[7] << 24);
            s_ctx.byte_rate   = (uint32_t)fmt[8] | ((uint32_t)fmt[9] << 8) |
                                ((uint32_t)fmt[10] << 16) | ((uint32_t)fmt[11] << 24);
            s_ctx.bits        = (uint16_t)(fmt[14] | (fmt[15] << 8));
            s_ctx.audio_format = (uint16_t)(fmt[0] | (fmt[1] << 8));
            got_fmt = true;

            if (size > want)
            {
                f_lseek(file, f_tell(file) + (size - want) + (size & 1));
            }
            else if (size & 1)
            {
                f_lseek(file, f_tell(file) + 1);
            }
        }
        else if (memcmp(chunk, "data", 4) == 0)
        {
            s_ctx.data_start = (uint32_t)f_tell(file);
            s_ctx.data_size  = size;
            return got_fmt;
        }
        else
        {
            FSIZE_t next = f_tell(file) + size + (size & 1);

            if (f_lseek(file, next) != FR_OK)
            {
                return false;
            }
        }
    }
}

static bool audio_begin_wav(void)
{
    if (!wav_parse(&s_ctx.file))
    {
        ESP_LOGE(AUDIO_TAG, "wav parse failed: %s", s_ctx.path);
        return false;
    }

    ESP_LOGI(AUDIO_TAG, "wav: fmt=%u ch=%u rate=%u bits=%u",
             s_ctx.audio_format, s_ctx.channels, (unsigned)s_ctx.sample_rate, s_ctx.bits);

    if (s_ctx.audio_format != 1)
    {
        ESP_LOGE(AUDIO_TAG, "unsupported wav format: %u", s_ctx.audio_format);
        return false;
    }

    if ((s_ctx.bits != 16 && s_ctx.bits != 24 && s_ctx.bits != 32) ||
        (s_ctx.channels != 1 && s_ctx.channels != 2) ||
        s_ctx.sample_rate < 8000 || s_ctx.byte_rate == 0)
    {
        ESP_LOGE(AUDIO_TAG, "unsupported wav: %u ch %u bit %u Hz",
                 s_ctx.channels, s_ctx.bits, (unsigned)s_ctx.sample_rate);
        return false;
    }

    f_lseek(&s_ctx.file, s_ctx.data_start);
    audio_start_stream();
    s_ctx.state = MOD_AUDIO_PLAYING;
    s_ctx.played_bytes = 0;

    return true;
}

static bool audio_begin_mp3(void)
{
    s_ctx.decoder = MP3InitDecoder();

    if (s_ctx.decoder == NULL)
    {
        ESP_LOGE(AUDIO_TAG, "mp3 decoder init failed");
        return false;
    }

    s_ctx.mp3_len = 0;
    s_ctx.mp3_eof = false;
    s_ctx.mp3_samples = 0;
    s_ctx.mp3_logged = false;
    s_ctx.sample_rate = 44100;
    s_ctx.channels = 2;
    audio_start_stream();
    s_ctx.state = MOD_AUDIO_PLAYING;
    ESP_LOGI(AUDIO_TAG, "mp3 decoder ready");

    return true;
}

static bool audio_begin_play(const char *path)
{
    const char *ext;

    audio_reset_state();
    snprintf(s_ctx.path, sizeof(s_ctx.path), "%s", path);
    ESP_LOGI(AUDIO_TAG, "play: %s", path);

    if (f_open(&s_ctx.file, path, FA_READ) != FR_OK)
    {
        ESP_LOGE(AUDIO_TAG, "open failed: %s", path);
        return false;
    }

    s_ctx.file_open = true;
    ext = strrchr(path, '.');
    s_ctx.is_mp3 = (ext != NULL && strcasecmp(ext, ".mp3") == 0);

    if (s_ctx.is_mp3)
    {
        return audio_begin_mp3();
    }

    return audio_begin_wav();
}

static void audio_finish_play(void)
{
    bool repeat = (mod_settings_get()->play_mode == MOD_PLAY_MODE_SINGLE);

    if (repeat && !s_ctx.is_mp3 && s_ctx.file_open)
    {
        f_lseek(&s_ctx.file, s_ctx.data_start);
        s_ctx.played_bytes = 0;
        return;
    }

    audio_reset_state();
    i2s_trx_stop();

    taskENTER_CRITICAL(&s_eof_mux);
    s_ctx.eof = true;
    taskEXIT_CRITICAL(&s_eof_mux);
}

static void audio_feed_wav(void)
{
    UINT br = 0;
    size_t written = 0;
    uint32_t frame_bytes = (uint32_t)s_ctx.channels * (s_ctx.bits / 8);
    uint32_t want = AUDIO_CHUNK_SIZE;

    /* 必须按整帧读取：24bit 立体声一帧 6 字节，4096 不是 6 的倍数，
     * 每次少读几个字节会让后续所有采样错位，进而变成噪声          */
    if (frame_bytes > 1)
    {
        want -= want % frame_bytes;
    }

    if (f_read(&s_ctx.file, s_ctx.buf, want, &br) != FR_OK || br == 0)
    {
        audio_finish_play();
        return;
    }

    uint8_t *out = s_ctx.buf;
    uint32_t out_len = br;

    /* 24/32bit -> 16bit；单声道 -> 双声道 */
    if (!(s_ctx.bits == 16 && s_ctx.channels == 2))
    {
        uint32_t bytes_per_sample = s_ctx.bits / 8;
        uint32_t samples = br / bytes_per_sample;
        uint32_t o = 0;

        for (uint32_t i = 0; i < samples; i++)
        {
            const uint8_t *s = s_ctx.buf + i * bytes_per_sample;
            int16_t v;

            if (s_ctx.bits == 16)
            {
                v = (int16_t)(s[0] | (s[1] << 8));
            }
            else if (s_ctx.bits == 24)
            {
                v = (int16_t)(s[1] | (s[2] << 8));
            }
            else
            {
                v = (int16_t)(s[2] | (s[3] << 8));
            }

            s_ctx.stereo_buf[o++] = (uint8_t)(v & 0xFF);
            s_ctx.stereo_buf[o++] = (uint8_t)((v >> 8) & 0xFF);

            if (s_ctx.channels == 1)
            {
                s_ctx.stereo_buf[o++] = (uint8_t)(v & 0xFF);
                s_ctx.stereo_buf[o++] = (uint8_t)((v >> 8) & 0xFF);
            }
        }

        out = s_ctx.stereo_buf;
        out_len = o;
    }

    while (written < out_len)
    {
        size_t n = i2s_tx_write(out + written, out_len - written);

        if (n == 0)
        {
            break;
        }

        written += n;
    }

    s_ctx.played_bytes += br;

    if (s_ctx.played_bytes >= s_ctx.data_size)
    {
        audio_finish_play();
    }
}

static bool audio_mp3_frame_ok(const uint8_t *p, int len)
{
    uint8_t ver, layer, bitrate_idx, rate_idx;

    if (len < 4 || p[0] != 0xFF || (p[1] & 0xE0) != 0xE0)
    {
        return false;
    }

    ver         = (uint8_t)((p[1] >> 3) & 0x03);
    layer       = (uint8_t)((p[1] >> 1) & 0x03);
    bitrate_idx = (uint8_t)((p[2] >> 4) & 0x0F);
    rate_idx    = (uint8_t)((p[2] >> 2) & 0x03);

    /* ver!=1(保留) layer==1(Layer III) 位率 1~14(排除自由码率/非法) 采样率合法 */
    return ver != 1 && layer == 1 && bitrate_idx >= 1 && bitrate_idx <= 14 && rate_idx != 3;
}

static void audio_feed_mp3(void)
{
    if (!s_ctx.mp3_eof && s_ctx.mp3_len < AUDIO_MP3_IN_SIZE)
    {
        UINT br = 0;

        if (f_read(&s_ctx.file, s_ctx.mp3_in + s_ctx.mp3_len,
                   AUDIO_MP3_IN_SIZE - s_ctx.mp3_len, &br) != FR_OK)
        {
            br = 0;
        }

        if (br == 0)
        {
            s_ctx.mp3_eof = true;
        }
        else
        {
            s_ctx.mp3_len += br;
        }
    }

    if (s_ctx.mp3_len <= 0)
    {
        audio_finish_play();
        return;
    }

    /* 只接受标准 MPEG1/2/2.5 Layer III 且非"自由码率"的帧。
     * 裸流里经常出现形似同步头的假帧，libhelix 遇到位率索引 0 会走自由码率分支，
     * 把"下一个同步头的距离"当成帧长往内部 mainBuf[1940] 里 memcpy，
     * 直接写爆堆内存（表现为随机崩溃/内核链表损坏），所以必须自己先校验。 */
    while (1)
    {
        int offset = MP3FindSyncWord(s_ctx.mp3_in, s_ctx.mp3_len);

        if (offset < 0)
        {
            s_ctx.mp3_len = 0;

            if (s_ctx.mp3_eof)
            {
                audio_finish_play();
            }

            return;
        }

        if (!audio_mp3_frame_ok(s_ctx.mp3_in + offset, s_ctx.mp3_len - offset))
        {
            memmove(s_ctx.mp3_in, s_ctx.mp3_in + offset + 1,
                    (size_t)(s_ctx.mp3_len - offset - 1));
            s_ctx.mp3_len -= offset + 1;
            continue;
        }

        if (offset > 0)
        {
            memmove(s_ctx.mp3_in, s_ctx.mp3_in + offset, s_ctx.mp3_len - offset);
            s_ctx.mp3_len -= offset;
        }

        break;
    }

    /* 缓冲里至少要有一整帧，避免解码器越界读缓冲尾部 */
    if (s_ctx.mp3_len < AUDIO_MP3_MAX_FRAME && !s_ctx.mp3_eof)
    {
        return;
    }

    uint8_t *read_ptr = s_ctx.mp3_in;
    int bytes_left = s_ctx.mp3_len;
    int err = MP3Decode(s_ctx.decoder, &read_ptr, &bytes_left, s_ctx.pcm, 0);

    if (err != ERR_MP3_NONE)
    {
        if (err != ERR_MP3_INDATA_UNDERFLOW)
        {
            s_ctx.mp3_len = 0;          /* 坏帧，丢掉缓冲重新找同步头 */
        }
        else if (s_ctx.mp3_eof)
        {
            audio_finish_play();
        }

        return;
    }

    int consumed = s_ctx.mp3_len - bytes_left;

    if (consumed > 0)
    {
        memmove(s_ctx.mp3_in, s_ctx.mp3_in + consumed, bytes_left);
        s_ctx.mp3_len = bytes_left;
    }

    MP3FrameInfo info;
    MP3GetLastFrameInfo(s_ctx.decoder, &info);

    if (!s_ctx.mp3_logged && info.samprate > 0)
    {
        s_ctx.mp3_logged = true;
        ESP_LOGI(AUDIO_TAG, "mp3: rate=%d ch=%d", info.samprate, info.nChans);

        /* 用首帧位率和剩余文件长度估算总时长，供播放页进度条使用 */
        FSIZE_t frame_pos = f_tell(&s_ctx.file) - (FSIZE_t)bytes_left;
        FSIZE_t file_size = f_size(&s_ctx.file);

        if (info.bitrate > 0 && file_size > frame_pos)
        {
            s_ctx.mp3_total_sec = (uint32_t)(((uint64_t)(file_size - frame_pos) * 8) /
                                             ((uint64_t)info.bitrate * 1000));
        }
    }

    if (info.samprate > 0 && (info.samprate != (int)s_ctx.sample_rate || info.nChans != s_ctx.channels))
    {
        s_ctx.sample_rate = (uint32_t)info.samprate;
        s_ctx.channels = (uint16_t)info.nChans;
        audio_start_stream();
    }

    if (info.outputSamps > 0)
    {
        size_t out_bytes = (size_t)info.outputSamps * sizeof(int16_t);
        i2s_tx_write((uint8_t *)s_ctx.pcm, out_bytes);
        s_ctx.mp3_samples += (uint32_t)(info.outputSamps / (info.nChans ? info.nChans : 1));
    }
}

static void audio_write_wav_header(FIL *file, uint32_t data_size)
{
    wav_header_t header;

    memset(&header, 0, sizeof(header));
    header.riff.chunk_id   = 0x46464952;    /* "RIFF" */
    header.riff.chunk_size = data_size + 36;
    header.riff.format     = 0x45564157;    /* "WAVE" */
    header.fmt.chunk_id    = 0x20746D66;    /* "fmt " */
    header.fmt.chunk_size  = 16;
    header.fmt.audio_format = 1;
    header.fmt.num_channels = 2;
    header.fmt.sample_rate  = AUDIO_REC_RATE;
    header.fmt.byte_rate    = AUDIO_REC_RATE * 4;
    header.fmt.block_align  = 4;
    header.fmt.bits_per_sample = 16;
    header.data.chunk_id   = 0x61746164;    /* "data" */
    header.data.chunk_size = data_size;

    UINT bw = 0;
    f_write(file, &header, sizeof(header), &bw);
}

static bool audio_record_begin(void)
{
    audio_reset_state();
    mod_storage_new_record_path(s_ctx.path, sizeof(s_ctx.path));

    if (f_open(&s_ctx.file, s_ctx.path, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK)
    {
        ESP_LOGE(AUDIO_TAG, "create record file failed: %s", s_ctx.path);
        return false;
    }

    s_ctx.file_open = true;
    audio_write_wav_header(&s_ctx.file, 0);

    es8388_adda_cfg(0, 1);              /* 关 DAC，开 ADC */
    es8388_input_cfg(0);
    es8388_mic_gain(8);
    es8388_alc_ctrl(3, 4, 4);
    es8388_output_cfg(0, 0);
    es8388_spkvol_set(0);
    es8388_sai_cfg(0, 3);
    xl9555_pin_write(SPK_EN_IO, 1);     /* 录音时关喇叭，避免啸叫 */
    i2s_trx_stop();
    i2s_set_samplerate_bits_sample(AUDIO_REC_RATE, I2S_BITS_PER_SAMPLE_16BIT);
    i2s_trx_start();

    s_ctx.rec_bytes = 0;
    s_ctx.state = MOD_AUDIO_RECORDING;
    snprintf(s_ctx.last_record, sizeof(s_ctx.last_record), "%s", s_ctx.path);

    return true;
}

static void audio_record_end(void)
{
    if (s_ctx.file_open)
    {
        audio_write_wav_header(&s_ctx.file, s_ctx.rec_bytes);
        f_close(&s_ctx.file);
        s_ctx.file_open = false;
    }

    i2s_trx_stop();
    s_ctx.state = MOD_AUDIO_IDLE;
    audio_apply_output();
    i2s_set_samplerate_bits_sample(AUDIO_REC_RATE, I2S_BITS_PER_SAMPLE_16BIT);
}

static void audio_task(void *arg)
{
    audio_msg_t msg;

    while (1)
    {
        bool playing = (s_ctx.state == MOD_AUDIO_PLAYING);
        TickType_t wait = playing ? pdMS_TO_TICKS(5) : pdMS_TO_TICKS(50);

        if (xQueueReceive(s_cmd_queue, &msg, wait) == pdTRUE)
        {
            switch (msg.cmd)
            {
                case CMD_PLAY:
                    audio_begin_play(msg.path);
                    break;

                case CMD_PAUSE_RESUME:
                    if (s_ctx.state == MOD_AUDIO_PLAYING)
                    {
                        i2s_trx_stop();
                        s_ctx.state = MOD_AUDIO_PAUSED;
                    }
                    else if (s_ctx.state == MOD_AUDIO_PAUSED)
                    {
                        i2s_trx_start();
                        s_ctx.state = MOD_AUDIO_PLAYING;
                    }
                    break;

                case CMD_STOP:
                    if (s_ctx.state == MOD_AUDIO_RECORDING)
                    {
                        audio_record_end();
                    }
                    else if (s_ctx.state == MOD_AUDIO_PLAYING || s_ctx.state == MOD_AUDIO_PAUSED)
                    {
                        audio_reset_state();
                        i2s_trx_stop();
                    }
                    break;

                case CMD_REC_START:
                    if (s_ctx.state == MOD_AUDIO_IDLE)
                    {
                        audio_record_begin();
                    }
                    break;

                case CMD_REC_STOP:
                    if (s_ctx.state == MOD_AUDIO_RECORDING)
                    {
                        audio_record_end();
                    }
                    break;

                case CMD_SET_VOLUME:
                    s_ctx.volume = msg.volume;

                    if (s_ctx.state == MOD_AUDIO_PLAYING || s_ctx.state == MOD_AUDIO_PAUSED)
                    {
                        es8388_spkvol_set(s_ctx.volume);
                        es8388_hpvol_set(s_ctx.volume);
                    }
                    break;

                default:
                    break;
            }
        }

        if (s_ctx.state == MOD_AUDIO_PLAYING)
        {
            if (s_ctx.is_mp3)
            {
                audio_feed_mp3();
            }
            else
            {
                audio_feed_wav();
            }
        }
        else if (s_ctx.state == MOD_AUDIO_RECORDING)
        {
            size_t br = i2s_rx_read(s_ctx.buf, AUDIO_CHUNK_SIZE);

            if (br > 0)
            {
                UINT bw = 0;
                f_write(&s_ctx.file, s_ctx.buf, br, &bw);
                s_ctx.rec_bytes += bw;
            }
        }
    }
}

static bool audio_send(audio_cmd_t cmd, const char *path, uint8_t volume)
{
    audio_msg_t msg;

    memset(&msg, 0, sizeof(msg));
    msg.cmd = cmd;
    msg.volume = volume;

    if (path != NULL)
    {
        snprintf(msg.path, sizeof(msg.path), "%s", path);
    }

    return xQueueSend(s_cmd_queue, &msg, pdMS_TO_TICKS(200)) == pdTRUE;
}

bool mod_audio_init(void)
{
    memset(&s_ctx, 0, sizeof(s_ctx));
    s_ctx.volume = mod_settings_get()->volume;
    s_ctx.state = MOD_AUDIO_IDLE;
    s_ctx.buf = malloc(AUDIO_CHUNK_SIZE);                 /* SD/SPI DMA 使用内部 RAM */
    s_ctx.stereo_buf = heap_caps_malloc(AUDIO_CHUNK_SIZE * 2, MALLOC_CAP_SPIRAM);
    s_ctx.mp3_in = heap_caps_malloc(AUDIO_MP3_IN_SIZE, MALLOC_CAP_SPIRAM);   /* 仅 CPU 访问，放 PSRAM */
    s_ctx.pcm = heap_caps_malloc(AUDIO_PCM_SAMPLES * sizeof(int16_t), MALLOC_CAP_SPIRAM);

    if (s_ctx.stereo_buf == NULL)
    {
        s_ctx.stereo_buf = malloc(AUDIO_CHUNK_SIZE * 2);
    }

    if (s_ctx.mp3_in == NULL)
    {
        s_ctx.mp3_in = malloc(AUDIO_MP3_IN_SIZE);
    }

    if (s_ctx.pcm == NULL)
    {
        s_ctx.pcm = malloc(AUDIO_PCM_SAMPLES * sizeof(int16_t));
    }

    if (s_ctx.buf == NULL || s_ctx.stereo_buf == NULL ||
        s_ctx.mp3_in == NULL || s_ctx.pcm == NULL)
    {
        ESP_LOGE(AUDIO_TAG, "buffer alloc failed");
        return false;
    }

    s_cmd_queue = xQueueCreate(8, sizeof(audio_msg_t));

    if (s_cmd_queue == NULL)
    {
        ESP_LOGE(AUDIO_TAG, "queue create failed");
        return false;
    }

    xTaskCreate(audio_task, "mod_audio", 8192, NULL, AUDIO_TASK_PRIO, NULL);

    return true;
}

bool mod_audio_play(const char *path)
{
    if (path == NULL || mod_usb_active() || mod_uac_active())
    {
        return false;
    }

    taskENTER_CRITICAL(&s_eof_mux);
    s_ctx.eof = false;
    taskEXIT_CRITICAL(&s_eof_mux);

    return audio_send(CMD_PLAY, path, 0);
}

void mod_audio_pause_resume(void)
{
    audio_send(CMD_PAUSE_RESUME, NULL, 0);
}

void mod_audio_stop(void)
{
    audio_send(CMD_STOP, NULL, 0);
}

bool mod_audio_record_start(void)
{
    if (mod_usb_active() || mod_uac_active())
    {
        return false;
    }

    return audio_send(CMD_REC_START, NULL, 0);
}

void mod_audio_record_stop(void)
{
    audio_send(CMD_REC_STOP, NULL, 0);
}

mod_audio_state_t mod_audio_state(void)
{
    return s_ctx.state;
}

void mod_audio_set_volume(uint8_t vol)
{
    if (vol > 30)
    {
        vol = 30;
    }

    mod_settings_get()->volume = vol;
    audio_send(CMD_SET_VOLUME, NULL, vol);
}

uint8_t mod_audio_volume(void)
{
    return s_ctx.volume;
}

uint32_t mod_audio_pos_sec(void)
{
    if (s_ctx.is_mp3)
    {
        return s_ctx.sample_rate ? (s_ctx.mp3_samples / s_ctx.sample_rate) : 0;
    }

    return s_ctx.byte_rate ? (s_ctx.played_bytes / s_ctx.byte_rate) : 0;
}

uint32_t mod_audio_total_sec(void)
{
    if (s_ctx.is_mp3)
    {
        return s_ctx.mp3_total_sec;
    }

    return s_ctx.byte_rate ? (s_ctx.data_size / s_ctx.byte_rate) : 0;
}

uint32_t mod_audio_record_sec(void)
{
    return s_ctx.rec_bytes / (AUDIO_REC_RATE * 4);
}

bool mod_audio_take_eof(void)
{
    bool eof;

    taskENTER_CRITICAL(&s_eof_mux);
    eof = s_ctx.eof;
    s_ctx.eof = false;
    taskEXIT_CRITICAL(&s_eof_mux);

    return eof;
}

const char *mod_audio_current_path(void)
{
    return s_ctx.path;
}

const char *mod_audio_last_record_path(void)
{
    return s_ctx.last_record;
}
