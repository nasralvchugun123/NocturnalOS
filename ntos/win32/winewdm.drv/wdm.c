/*
 * PROJECT:     NocturnalOS
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     mmdevapi audio driver on top of the waveOut API (WDM audio)
 * COPYRIGHT:   Copyright 2026 Nasral vchugun
 */

/*
 * Wine's mmdevapi talks to its audio drivers through a small call table
 * (dlls/mmdevapi/unixlib.h). On Wine the drivers are Unix libraries (ALSA,
 * PulseAudio, OSS); here the table is exported by this dll and the device
 * behind it is the system waveOut, i.e. wdmaud.drv and the kernel streaming
 * stack. The stream bookkeeping follows wineoss.drv: the client writes into a
 * local ring buffer and a per-stream timer thread moves it to the device once
 * per period.
 *
 * Only rendering is provided. Whatever format the client asks for (8/16/24/32
 * bit PCM or 32 bit float, up to 8 channels) is converted to 16 bit PCM mono
 * or stereo for waveOut, which is also where stream and session volume is
 * applied.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#define COBJMACROS
#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winternl.h"
#include "winreg.h"
#include "mmsystem.h"
#include "mmddk.h"
#include "mmreg.h"
#include "initguid.h"
#include "ks.h"
#include "ksmedia.h"
#include "audioclient.h"
#include "mmdeviceapi.h"

#include "wine/debug.h"

#include "../mmdevapi/unixcall.h"
#include "../mmdevapi/unixlib.h"

WINE_DEFAULT_DEBUG_CHANNEL(wdmaudio);

#define NUM_WAVE_HDRS   4

static const REFERENCE_TIME def_period = 100000; /* 10 ms */
static const REFERENCE_TIME min_period = 50000;  /*  5 ms */

/* Mix format handed to shared-mode clients, like Windows: 32 bit float stereo */
#define MIX_RATE        48000
#define MIX_CHANNELS    2

struct wdm_stream
{
    WAVEFORMATEX *fmt;
    EDataFlow flow;
    UINT flags;
    AUDCLNT_SHAREMODE share;
    HANDLE event;

    UINT device_id;
    HWAVEOUT hwo;
    WORD out_channels;              /* channels sent to waveOut (1 or 2) */
    WAVEHDR hdrs[NUM_WAVE_HDRS];
    UINT32 hdr_frames[NUM_WAVE_HDRS];
    UINT32 hdr_capacity;            /* frames each header can hold */

    BOOL playing, mute, please_quit;
    UINT64 written_frames, last_pos_frames;
    UINT32 period_frames, bufsize_frames, held_frames, tmp_buffer_frames, in_dev_frames;
    UINT32 lcl_offs_frames;         /* offset into local_buffer where valid data starts */
    REFERENCE_TIME period;

    BYTE *local_buffer, *tmp_buffer;
    INT32 getbuf_last;              /* <0 when using tmp_buffer */

    float vols[8];                  /* master * stream * session, per channel */
    float gain_l[8], gain_r[8];     /* downmix of each client channel to left/right */

    CRITICAL_SECTION lock;
};

static NTSTATUS wdm_not_implemented(void *args)
{
    return STATUS_SUCCESS;
}

static int muldiv(int a, int b, int c)
{
    LONGLONG ret;

    if (!c) return -1;
    if (c < 0)
    {
        a = -a;
        c = -c;
    }
    if ((a < 0 && b < 0) || (a >= 0 && b >= 0))
        ret = (((LONGLONG)a * b) + (c / 2)) / c;
    else
        ret = (((LONGLONG)a * b) - (c / 2)) / c;
    if (ret > 2147483647 || ret < -2147483647) return -1;
    return ret;
}

static void wdm_lock(struct wdm_stream *stream)
{
    EnterCriticalSection(&stream->lock);
}

static void wdm_unlock(struct wdm_stream *stream)
{
    LeaveCriticalSection(&stream->lock);
}

static NTSTATUS wdm_unlock_result(struct wdm_stream *stream, HRESULT *result, HRESULT value)
{
    *result = value;
    wdm_unlock(stream);
    return STATUS_SUCCESS;
}

static struct wdm_stream *handle_get_stream(stream_handle h)
{
    return (struct wdm_stream *)(UINT_PTR)h;
}

/* Device names are "wave<n>", n being the waveOut device id */
static BOOL parse_device(const char *device, UINT *id)
{
    char *end;
    unsigned long n;

    if (!device || strncmp(device, "wave", 4))
        return FALSE;
    n = strtoul(device + 4, &end, 10);
    if (*end || n >= waveOutGetNumDevs())
        return FALSE;
    *id = n;
    return TRUE;
}

static UINT get_channel_mask(unsigned int channels)
{
    switch (channels)
    {
    case 1: return KSAUDIO_SPEAKER_MONO;
    case 2: return KSAUDIO_SPEAKER_STEREO;
    case 3: return KSAUDIO_SPEAKER_STEREO | SPEAKER_LOW_FREQUENCY;
    case 4: return KSAUDIO_SPEAKER_QUAD;
    case 5: return KSAUDIO_SPEAKER_QUAD | SPEAKER_LOW_FREQUENCY;
    case 6: return KSAUDIO_SPEAKER_5POINT1;
    case 7: return KSAUDIO_SPEAKER_5POINT1 | SPEAKER_BACK_CENTER;
    case 8: return KSAUDIO_SPEAKER_7POINT1_SURROUND;
    }
    return 0;
}

enum sample_type { SAMPLE_BAD, SAMPLE_U8, SAMPLE_S16, SAMPLE_S24, SAMPLE_S32, SAMPLE_F32 };

static enum sample_type get_sample_type(const WAVEFORMATEX *fmt)
{
    const WAVEFORMATEXTENSIBLE *fmtex = (const WAVEFORMATEXTENSIBLE *)fmt;
    BOOL pcm = fmt->wFormatTag == WAVE_FORMAT_PCM ||
               (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && IsEqualGUID(&fmtex->SubFormat, &KSDATAFORMAT_SUBTYPE_PCM));
    BOOL flt = fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
               (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && IsEqualGUID(&fmtex->SubFormat, &KSDATAFORMAT_SUBTYPE_IEEE_FLOAT));

    if (pcm)
    {
        switch (fmt->wBitsPerSample)
        {
        case 8: return SAMPLE_U8;
        case 16: return SAMPLE_S16;
        case 24: return SAMPLE_S24;
        case 32: return SAMPLE_S32;
        }
    }
    else if (flt && fmt->wBitsPerSample == 32)
        return SAMPLE_F32;
    return SAMPLE_BAD;
}

static float read_sample(const BYTE *p, enum sample_type type)
{
    switch (type)
    {
    case SAMPLE_U8:  return (p[0] - 128) / 128.0f;
    case SAMPLE_S16: return *(const INT16 *)p / 32768.0f;
    case SAMPLE_S24: return (INT32)((UINT32)p[0] << 8 | (UINT32)p[1] << 16 | (UINT32)p[2] << 24) / 2147483648.0f;
    case SAMPLE_S32: return *(const INT32 *)p / 2147483648.0f;
    case SAMPLE_F32: return *(const float *)p;
    default:         return 0.0f;
    }
}

static INT16 to_s16(float v)
{
    v *= 32767.0f;
    if (v >= 32767.0f) return 32767;
    if (v <= -32768.0f) return -32768;
    return (INT16)(v < 0.0f ? v - 0.5f : v + 0.5f);
}

/* Works out how each client channel lands on left/right. Channels follow the
 * bit order of the channel mask (FL FR FC LFE BL BR FLC FRC BC SL SR ...). */
static void setup_downmix(struct wdm_stream *stream)
{
    const WAVEFORMATEXTENSIBLE *fmtex = (const WAVEFORMATEXTENSIBLE *)stream->fmt;
    const float k = 0.7071f;
    DWORD mask, bit;
    UINT c;

    if (stream->fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && fmtex->dwChannelMask)
        mask = fmtex->dwChannelMask;
    else
        mask = get_channel_mask(stream->fmt->nChannels);

    for (c = 0, bit = 1; c < stream->fmt->nChannels && c < 8; c++)
    {
        while (bit && !(mask & bit))
            bit <<= 1;
        switch (bit)
        {
        case SPEAKER_FRONT_LEFT:            stream->gain_l[c] = 1.0f; stream->gain_r[c] = 0.0f; break;
        case SPEAKER_FRONT_RIGHT:           stream->gain_l[c] = 0.0f; stream->gain_r[c] = 1.0f; break;
        case SPEAKER_FRONT_CENTER:
        case SPEAKER_BACK_CENTER:
        case SPEAKER_TOP_CENTER:            stream->gain_l[c] = k;    stream->gain_r[c] = k;    break;
        case SPEAKER_LOW_FREQUENCY:         stream->gain_l[c] = 0.0f; stream->gain_r[c] = 0.0f; break;
        case SPEAKER_BACK_LEFT:
        case SPEAKER_SIDE_LEFT:
        case SPEAKER_FRONT_LEFT_OF_CENTER:  stream->gain_l[c] = k;    stream->gain_r[c] = 0.0f; break;
        case SPEAKER_BACK_RIGHT:
        case SPEAKER_SIDE_RIGHT:
        case SPEAKER_FRONT_RIGHT_OF_CENTER: stream->gain_l[c] = 0.0f; stream->gain_r[c] = k;    break;
        default:
            /* no mask bit left: plain left/right alternation */
            stream->gain_l[c] = (c & 1) ? 0.0f : 1.0f;
            stream->gain_r[c] = (c & 1) ? 1.0f : 0.0f;
            break;
        }
        if (bit)
            bit <<= 1;
    }
}

/* Converts frames of the client format into 16 bit mono/stereo */
static void convert_frames(struct wdm_stream *stream, const BYTE *src, INT16 *dst, UINT32 frames)
{
    const WAVEFORMATEX *fmt = stream->fmt;
    enum sample_type type = get_sample_type(fmt);
    UINT bytes = fmt->wBitsPerSample / 8, ch = min(fmt->nChannels, 8), i, c;
    float s, l, r;

    for (i = 0; i < frames; i++, src += fmt->nBlockAlign)
    {
        if (stream->mute)
        {
            *dst++ = 0;
            if (stream->out_channels == 2)
                *dst++ = 0;
            continue;
        }
        if (stream->out_channels == 1)
        {
            *dst++ = to_s16(read_sample(src, type) * stream->vols[0]);
            continue;
        }
        if (ch == 1)
        {
            dst[0] = dst[1] = to_s16(read_sample(src, type) * stream->vols[0]);
            dst += 2;
            continue;
        }
        l = r = 0.0f;
        for (c = 0; c < ch; c++)
        {
            s = read_sample(src + c * bytes, type) * stream->vols[c];
            l += s * stream->gain_l[c];
            r += s * stream->gain_r[c];
        }
        dst[0] = to_s16(l);
        dst[1] = to_s16(r);
        dst += 2;
    }
}

static HRESULT check_format(AUDCLNT_SHAREMODE share, const WAVEFORMATEX *fmt)
{
    const WAVEFORMATEXTENSIBLE *fmtex = (const WAVEFORMATEXTENSIBLE *)fmt;

    if (!fmt || get_sample_type(fmt) == SAMPLE_BAD)
        return AUDCLNT_E_UNSUPPORTED_FORMAT;
    if (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
        (fmtex->Format.nAvgBytesPerSec == 0 ||
         fmtex->Format.nBlockAlign == 0 ||
         fmtex->Samples.wValidBitsPerSample > fmtex->Format.wBitsPerSample))
        return E_INVALIDARG;
    if (fmt->nChannels == 0 || fmt->nChannels > 8 || fmt->nSamplesPerSec < 8000 || fmt->nSamplesPerSec > 192000)
        return AUDCLNT_E_UNSUPPORTED_FORMAT;
    if (fmt->nBlockAlign != fmt->nChannels * fmt->wBitsPerSample / 8 ||
        fmt->nAvgBytesPerSec != fmt->nBlockAlign * fmt->nSamplesPerSec)
        return E_INVALIDARG;
    if (share == AUDCLNT_SHAREMODE_EXCLUSIVE && fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
        (fmtex->dwChannelMask == 0 || fmtex->dwChannelMask & SPEAKER_RESERVED))
        return S_FALSE;
    return S_OK;
}

static void fill_out_format(WAVEFORMATEX *out, const WAVEFORMATEX *fmt, WORD out_channels)
{
    out->wFormatTag = WAVE_FORMAT_PCM;
    out->nChannels = out_channels;
    out->nSamplesPerSec = fmt->nSamplesPerSec;
    out->wBitsPerSample = 16;
    out->nBlockAlign = out_channels * 2;
    out->nAvgBytesPerSec = out->nBlockAlign * out->nSamplesPerSec;
    out->cbSize = 0;
}

static WAVEFORMATEXTENSIBLE *clone_format(const WAVEFORMATEX *fmt)
{
    WAVEFORMATEXTENSIBLE *ret;
    size_t size = fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE ? sizeof(WAVEFORMATEXTENSIBLE) : sizeof(WAVEFORMATEX);

    ret = malloc(size);
    if (!ret)
        return NULL;
    memcpy(ret, fmt, size);
    ret->Format.cbSize = size - sizeof(WAVEFORMATEX);
    return ret;
}

static NTSTATUS wdm_process_attach(void *args)
{
    return STATUS_SUCCESS;
}

static NTSTATUS wdm_main_loop(void *args)
{
    struct main_loop_params *params = args;
    SetEvent(params->event);
    return STATUS_SUCCESS;
}

static NTSTATUS wdm_test_connect(void *args)
{
    struct test_connect_params *params = args;

    params->priority = waveOutGetNumDevs() ? Priority_Preferred : Priority_Low;
    return STATUS_SUCCESS;
}

static NTSTATUS wdm_get_endpoint_ids(void *args)
{
    struct get_endpoint_ids_params *params = args;
    unsigned int i, num, needed, offset, name_len, device_len;
    struct endpoint *endpoint = params->endpoints;
    WCHAR name[MAXPNAMELEN];
    char device[16];
    WAVEOUTCAPSW caps;

    num = params->flow == eRender ? waveOutGetNumDevs() : 0;

    offset = needed = num * sizeof(*params->endpoints);
    for (i = 0; i < num; i++)
    {
        if (waveOutGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR)
            lstrcpynW(name, caps.szPname, ARRAYSIZE(name));
        else
            lstrcpyW(name, L"Speakers");
        sprintf(device, "wave%u", i);

        name_len = lstrlenW(name) + 1;
        device_len = strlen(device) + 1;
        needed += name_len * sizeof(WCHAR) + ((device_len + 1) & ~1);

        if (needed <= params->size)
        {
            endpoint->name = offset;
            memcpy((char *)params->endpoints + offset, name, name_len * sizeof(WCHAR));
            offset += name_len * sizeof(WCHAR);
            endpoint->device = offset;
            memcpy((char *)params->endpoints + offset, device, device_len);
            offset += (device_len + 1) & ~1;
            endpoint++;
        }
    }

    params->num = num;
    params->default_idx = 0;
    if (needed > params->size)
    {
        params->size = needed;
        params->result = HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    }
    else
        params->result = S_OK;
    return STATUS_SUCCESS;
}

static void free_stream(struct wdm_stream *stream)
{
    unsigned int i;

    if (stream->hwo)
    {
        waveOutReset(stream->hwo);
        for (i = 0; i < NUM_WAVE_HDRS; i++)
        {
            if (stream->hdrs[i].dwFlags & WHDR_PREPARED)
                waveOutUnprepareHeader(stream->hwo, &stream->hdrs[i], sizeof(WAVEHDR));
            free(stream->hdrs[i].lpData);
        }
        waveOutClose(stream->hwo);
    }
    free(stream->local_buffer);
    free(stream->tmp_buffer);
    free(stream->fmt);
    DeleteCriticalSection(&stream->lock);
    free(stream);
}

static NTSTATUS wdm_create_stream(void *args)
{
    struct create_stream_params *params = args;
    struct wdm_stream *stream;
    WAVEFORMATEXTENSIBLE *fmtex;
    WAVEFORMATEX out_fmt;
    MMRESULT mr;
    unsigned int i;

    if (params->flow != eRender)
    {
        params->result = AUDCLNT_E_UNSUPPORTED_FORMAT;
        return STATUS_SUCCESS;
    }

    params->result = check_format(params->share, params->fmt);
    if (FAILED(params->result))
        return STATUS_SUCCESS;

    stream = calloc(1, sizeof(*stream));
    if (!stream)
    {
        params->result = E_OUTOFMEMORY;
        return STATUS_SUCCESS;
    }
    InitializeCriticalSection(&stream->lock);
    stream->flow = params->flow;

    if (!parse_device(params->device, &stream->device_id))
    {
        params->result = AUDCLNT_E_DEVICE_INVALIDATED;
        goto exit;
    }

    fmtex = clone_format(params->fmt);
    if (!fmtex)
    {
        params->result = E_OUTOFMEMORY;
        goto exit;
    }
    stream->fmt = &fmtex->Format;
    for (i = 0; i < ARRAYSIZE(stream->vols); i++)
        stream->vols[i] = 1.0f;
    setup_downmix(stream);

    stream->out_channels = params->fmt->nChannels == 1 ? 1 : 2;
    fill_out_format(&out_fmt, params->fmt, stream->out_channels);
    mr = waveOutOpen(&stream->hwo, stream->device_id, &out_fmt, 0, 0, CALLBACK_NULL);
    if (mr != MMSYSERR_NOERROR)
    {
        WARN("waveOutOpen(%u, %lu Hz, %u ch) failed: %u\n", stream->device_id,
             out_fmt.nSamplesPerSec, out_fmt.nChannels, mr);
        stream->hwo = NULL;
        params->result = mr == WAVERR_BADFORMAT ? AUDCLNT_E_UNSUPPORTED_FORMAT : AUDCLNT_E_DEVICE_INVALIDATED;
        goto exit;
    }

    stream->period = params->period;
    stream->period_frames = muldiv(params->fmt->nSamplesPerSec, params->period, 10000000);
    stream->bufsize_frames = muldiv(params->duration, params->fmt->nSamplesPerSec, 10000000);
    if (params->share == AUDCLNT_SHAREMODE_EXCLUSIVE && stream->period_frames)
        stream->bufsize_frames -= stream->bufsize_frames % stream->period_frames;
    if (stream->bufsize_frames < stream->period_frames)
        stream->bufsize_frames = stream->period_frames;

    stream->local_buffer = calloc(stream->bufsize_frames, params->fmt->nBlockAlign);
    if (!stream->local_buffer)
    {
        params->result = E_OUTOFMEMORY;
        goto exit;
    }

    /* Each header carries up to one period of converted audio */
    stream->hdr_capacity = stream->period_frames;
    for (i = 0; i < NUM_WAVE_HDRS; i++)
    {
        stream->hdrs[i].lpData = malloc(stream->hdr_capacity * out_fmt.nBlockAlign);
        if (!stream->hdrs[i].lpData)
        {
            params->result = E_OUTOFMEMORY;
            goto exit;
        }
        stream->hdrs[i].dwBufferLength = stream->hdr_capacity * out_fmt.nBlockAlign;
        if (waveOutPrepareHeader(stream->hwo, &stream->hdrs[i], sizeof(WAVEHDR)) != MMSYSERR_NOERROR)
        {
            params->result = E_FAIL;
            goto exit;
        }
        stream->hdrs[i].dwFlags |= WHDR_DONE; /* free to use */
    }

    stream->share = params->share;
    stream->flags = params->flags;

exit:
    if (FAILED(params->result))
        free_stream(stream);
    else
    {
        *params->channel_count = params->fmt->nChannels;
        *params->stream = (stream_handle)(UINT_PTR)stream;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS wdm_release_stream(void *args)
{
    struct release_stream_params *params = args;
    struct wdm_stream *stream = handle_get_stream(params->stream);

    if (params->timer_thread)
    {
        stream->please_quit = TRUE;
        WaitForSingleObject(params->timer_thread, INFINITE);
        CloseHandle(params->timer_thread);
    }

    free_stream(stream);
    params->result = S_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS wdm_start(void *args)
{
    struct start_params *params = args;
    struct wdm_stream *stream = handle_get_stream(params->stream);

    wdm_lock(stream);
    if ((stream->flags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK) && !stream->event)
        return wdm_unlock_result(stream, &params->result, AUDCLNT_E_EVENTHANDLE_NOT_SET);
    if (stream->playing)
        return wdm_unlock_result(stream, &params->result, AUDCLNT_E_NOT_STOPPED);
    stream->playing = TRUE;
    waveOutRestart(stream->hwo);
    return wdm_unlock_result(stream, &params->result, S_OK);
}

static NTSTATUS wdm_stop(void *args)
{
    struct stop_params *params = args;
    struct wdm_stream *stream = handle_get_stream(params->stream);

    wdm_lock(stream);
    if (!stream->playing)
        return wdm_unlock_result(stream, &params->result, S_FALSE);
    stream->playing = FALSE;
    /* What waveOut still holds stays in held_frames and is played on restart */
    waveOutPause(stream->hwo);
    return wdm_unlock_result(stream, &params->result, S_OK);
}

static NTSTATUS wdm_reset(void *args)
{
    struct reset_params *params = args;
    struct wdm_stream *stream = handle_get_stream(params->stream);
    unsigned int i;

    wdm_lock(stream);
    if (stream->playing)
        return wdm_unlock_result(stream, &params->result, AUDCLNT_E_NOT_STOPPED);
    if (stream->getbuf_last)
        return wdm_unlock_result(stream, &params->result, AUDCLNT_E_BUFFER_OPERATION_PENDING);

    waveOutReset(stream->hwo);
    for (i = 0; i < NUM_WAVE_HDRS; i++)
        stream->hdr_frames[i] = 0;

    stream->written_frames = 0;
    stream->last_pos_frames = 0;
    stream->held_frames = 0;
    stream->lcl_offs_frames = 0;
    stream->in_dev_frames = 0;
    return wdm_unlock_result(stream, &params->result, S_OK);
}

/* Takes back the headers waveOut has finished and returns how many frames they held */
static UINT32 reap_headers(struct wdm_stream *stream)
{
    UINT32 done = 0;
    unsigned int i;

    for (i = 0; i < NUM_WAVE_HDRS; i++)
    {
        if (stream->hdr_frames[i] && (stream->hdrs[i].dwFlags & WHDR_DONE))
        {
            done += stream->hdr_frames[i];
            stream->hdr_frames[i] = 0;
        }
    }
    return done;
}

static void wdm_write_data(struct wdm_stream *stream)
{
    UINT32 advanced, new_frames, offs, chunk, n;
    unsigned int i;
    WAVEHDR *hdr;

    /*        vvvvvv - in_dev_frames
     * [--xxxxxxxxxx]
     *       [xxxxxxxxxx--]
     *        ^^^^^^^^^^ - held_frames
     *        ^ - lcl_offs_frames
     */
    advanced = reap_headers(stream);
    if (advanced > stream->in_dev_frames)
        advanced = stream->in_dev_frames;
    if (advanced > stream->held_frames)
        advanced = stream->held_frames;
    stream->lcl_offs_frames = (stream->lcl_offs_frames + advanced) % stream->bufsize_frames;
    stream->held_frames -= advanced;
    stream->in_dev_frames -= advanced;

    for (i = 0; i < NUM_WAVE_HDRS && stream->held_frames > stream->in_dev_frames; i++)
    {
        hdr = &stream->hdrs[i];
        if (stream->hdr_frames[i] || !(hdr->dwFlags & WHDR_DONE))
            continue;

        new_frames = stream->held_frames - stream->in_dev_frames;
        n = min(new_frames, stream->hdr_capacity);
        offs = (stream->lcl_offs_frames + stream->in_dev_frames) % stream->bufsize_frames;
        chunk = min(n, stream->bufsize_frames - offs);

        convert_frames(stream, stream->local_buffer + offs * stream->fmt->nBlockAlign,
                       (INT16 *)hdr->lpData, chunk);
        if (n > chunk)
            convert_frames(stream, stream->local_buffer,
                           (INT16 *)hdr->lpData + chunk * stream->out_channels, n - chunk);

        hdr->dwBufferLength = n * stream->out_channels * sizeof(INT16);
        hdr->dwFlags &= ~WHDR_DONE;
        if (waveOutWrite(stream->hwo, hdr, sizeof(WAVEHDR)) != MMSYSERR_NOERROR)
        {
            WARN("waveOutWrite failed\n");
            hdr->dwFlags |= WHDR_DONE;
            break;
        }
        stream->hdr_frames[i] = n;
        stream->in_dev_frames += n;
    }
}

static NTSTATUS wdm_timer_loop(void *args)
{
    struct timer_loop_params *params = args;
    struct wdm_stream *stream = handle_get_stream(params->stream);
    LARGE_INTEGER now, next, freq;
    LONGLONG period_ticks, adjust;
    DWORD delay_ms;

    QueryPerformanceFrequency(&freq);
    wdm_lock(stream);
    period_ticks = stream->period * freq.QuadPart / 10000000;
    QueryPerformanceCounter(&now);
    next.QuadPart = now.QuadPart + period_ticks;

    while (!stream->please_quit)
    {
        if (stream->playing && stream->held_frames)
            wdm_write_data(stream);
        if (stream->event)
            SetEvent(stream->event);
        wdm_unlock(stream);

        QueryPerformanceCounter(&now);
        adjust = next.QuadPart - now.QuadPart;
        if (adjust < 0)
            adjust = 0;
        delay_ms = (DWORD)(adjust * 1000 / freq.QuadPart);
        Sleep(delay_ms ? delay_ms : 1);

        wdm_lock(stream);
        next.QuadPart += period_ticks;
        QueryPerformanceCounter(&now);
        if (now.QuadPart - next.QuadPart > period_ticks * 4) /* fell far behind, resync */
            next.QuadPart = now.QuadPart + period_ticks;
    }

    wdm_unlock(stream);
    return STATUS_SUCCESS;
}

static void silence_buffer(struct wdm_stream *stream, BYTE *buffer, UINT32 frames)
{
    if (get_sample_type(stream->fmt) == SAMPLE_U8)
        memset(buffer, 128, frames * stream->fmt->nBlockAlign);
    else
        memset(buffer, 0, frames * stream->fmt->nBlockAlign);
}

static NTSTATUS wdm_get_render_buffer(void *args)
{
    struct get_render_buffer_params *params = args;
    struct wdm_stream *stream = handle_get_stream(params->stream);
    UINT32 write_pos, frames = params->frames;
    BYTE **data = params->data;

    wdm_lock(stream);

    if (stream->getbuf_last)
        return wdm_unlock_result(stream, &params->result, AUDCLNT_E_OUT_OF_ORDER);
    if (!frames)
        return wdm_unlock_result(stream, &params->result, S_OK);
    if (stream->held_frames + frames > stream->bufsize_frames)
        return wdm_unlock_result(stream, &params->result, AUDCLNT_E_BUFFER_TOO_LARGE);

    write_pos = (stream->lcl_offs_frames + stream->held_frames) % stream->bufsize_frames;
    if (write_pos + frames > stream->bufsize_frames)
    {
        if (stream->tmp_buffer_frames < frames)
        {
            free(stream->tmp_buffer);
            stream->tmp_buffer = malloc(frames * stream->fmt->nBlockAlign);
            if (!stream->tmp_buffer)
            {
                stream->tmp_buffer_frames = 0;
                return wdm_unlock_result(stream, &params->result, E_OUTOFMEMORY);
            }
            stream->tmp_buffer_frames = frames;
        }
        *data = stream->tmp_buffer;
        stream->getbuf_last = -(INT32)frames;
    }
    else
    {
        *data = stream->local_buffer + write_pos * stream->fmt->nBlockAlign;
        stream->getbuf_last = frames;
    }

    silence_buffer(stream, *data, frames);
    return wdm_unlock_result(stream, &params->result, S_OK);
}

static void wdm_wrap_buffer(struct wdm_stream *stream, BYTE *buffer, UINT32 written_frames)
{
    UINT32 write_offs_frames = (stream->lcl_offs_frames + stream->held_frames) % stream->bufsize_frames;
    UINT32 write_offs_bytes = write_offs_frames * stream->fmt->nBlockAlign;
    UINT32 chunk_bytes = (stream->bufsize_frames - write_offs_frames) * stream->fmt->nBlockAlign;
    UINT32 written_bytes = written_frames * stream->fmt->nBlockAlign;

    if (written_bytes <= chunk_bytes)
        memcpy(stream->local_buffer + write_offs_bytes, buffer, written_bytes);
    else
    {
        memcpy(stream->local_buffer + write_offs_bytes, buffer, chunk_bytes);
        memcpy(stream->local_buffer, buffer + chunk_bytes, written_bytes - chunk_bytes);
    }
}

static NTSTATUS wdm_release_render_buffer(void *args)
{
    struct release_render_buffer_params *params = args;
    struct wdm_stream *stream = handle_get_stream(params->stream);
    UINT32 written_frames = params->written_frames;
    BYTE *buffer;

    wdm_lock(stream);

    if (!written_frames)
    {
        stream->getbuf_last = 0;
        return wdm_unlock_result(stream, &params->result, S_OK);
    }
    if (!stream->getbuf_last)
        return wdm_unlock_result(stream, &params->result, AUDCLNT_E_OUT_OF_ORDER);
    if (written_frames > (UINT32)(stream->getbuf_last >= 0 ? stream->getbuf_last : -stream->getbuf_last))
        return wdm_unlock_result(stream, &params->result, AUDCLNT_E_INVALID_SIZE);

    if (stream->getbuf_last >= 0)
        buffer = stream->local_buffer + stream->fmt->nBlockAlign *
                 ((stream->lcl_offs_frames + stream->held_frames) % stream->bufsize_frames);
    else
        buffer = stream->tmp_buffer;

    if (params->flags & AUDCLNT_BUFFERFLAGS_SILENT)
        silence_buffer(stream, buffer, written_frames);
    if (stream->getbuf_last < 0)
        wdm_wrap_buffer(stream, buffer, written_frames);

    stream->held_frames += written_frames;
    stream->written_frames += written_frames;
    stream->getbuf_last = 0;
    return wdm_unlock_result(stream, &params->result, S_OK);
}

static NTSTATUS wdm_get_capture_buffer(void *args)
{
    struct get_capture_buffer_params *params = args;
    params->result = AUDCLNT_E_WRONG_ENDPOINT_TYPE;
    return STATUS_SUCCESS;
}

static NTSTATUS wdm_release_capture_buffer(void *args)
{
    struct release_capture_buffer_params *params = args;
    params->result = AUDCLNT_E_WRONG_ENDPOINT_TYPE;
    return STATUS_SUCCESS;
}

static NTSTATUS wdm_is_format_supported(void *args)
{
    struct is_format_supported_params *params = args;
    WAVEFORMATEX out_fmt;
    UINT id;

    if (params->flow != eRender || !parse_device(params->device, &id))
    {
        params->result = AUDCLNT_E_DEVICE_INVALIDATED;
        return STATUS_SUCCESS;
    }
    params->result = check_format(params->share, params->fmt_in);
    if (FAILED(params->result))
        return STATUS_SUCCESS;

    fill_out_format(&out_fmt, params->fmt_in, params->fmt_in->nChannels == 1 ? 1 : 2);
    if (waveOutOpen(NULL, id, &out_fmt, 0, 0, WAVE_FORMAT_QUERY) != MMSYSERR_NOERROR)
        params->result = AUDCLNT_E_UNSUPPORTED_FORMAT;
    return STATUS_SUCCESS;
}

static NTSTATUS wdm_get_mix_format(void *args)
{
    struct get_mix_format_params *params = args;
    WAVEFORMATEXTENSIBLE *fmt = params->fmt;
    UINT id;

    if (params->flow != eRender)
    {
        params->result = params->flow == eCapture ? AUDCLNT_E_DEVICE_INVALIDATED : E_UNEXPECTED;
        return STATUS_SUCCESS;
    }
    if (!parse_device(params->device, &id))
    {
        params->result = AUDCLNT_E_DEVICE_INVALIDATED;
        return STATUS_SUCCESS;
    }

    fmt->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    fmt->Format.nChannels = MIX_CHANNELS;
    fmt->Format.nSamplesPerSec = MIX_RATE;
    fmt->Format.wBitsPerSample = 32;
    fmt->Format.nBlockAlign = fmt->Format.nChannels * fmt->Format.wBitsPerSample / 8;
    fmt->Format.nAvgBytesPerSec = fmt->Format.nSamplesPerSec * fmt->Format.nBlockAlign;
    fmt->Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    fmt->Samples.wValidBitsPerSample = 32;
    fmt->dwChannelMask = get_channel_mask(MIX_CHANNELS);
    fmt->SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;

    params->result = S_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS wdm_get_device_period(void *args)
{
    struct get_device_period_params *params = args;

    if (params->def_period)
        *params->def_period = def_period;
    if (params->min_period)
        *params->min_period = min_period;
    params->result = S_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS wdm_get_buffer_size(void *args)
{
    struct get_buffer_size_params *params = args;
    struct wdm_stream *stream = handle_get_stream(params->stream);

    wdm_lock(stream);
    *params->frames = stream->bufsize_frames;
    return wdm_unlock_result(stream, &params->result, S_OK);
}

static NTSTATUS wdm_get_latency(void *args)
{
    struct get_latency_params *params = args;
    struct wdm_stream *stream = handle_get_stream(params->stream);

    wdm_lock(stream);
    /* one period in our ring plus up to NUM_WAVE_HDRS periods queued in waveOut */
    *params->latency = stream->period * 2 + 6666;
    return wdm_unlock_result(stream, &params->result, S_OK);
}

static NTSTATUS wdm_get_current_padding(void *args)
{
    struct get_current_padding_params *params = args;
    struct wdm_stream *stream = handle_get_stream(params->stream);

    wdm_lock(stream);
    *params->padding = stream->held_frames;
    return wdm_unlock_result(stream, &params->result, S_OK);
}

static NTSTATUS wdm_get_next_packet_size(void *args)
{
    struct get_next_packet_size_params *params = args;
    struct wdm_stream *stream = handle_get_stream(params->stream);

    wdm_lock(stream);
    *params->frames = 0; /* render only, capture packets never come */
    return wdm_unlock_result(stream, &params->result, S_OK);
}

static NTSTATUS wdm_get_frequency(void *args)
{
    struct get_frequency_params *params = args;
    struct wdm_stream *stream = handle_get_stream(params->stream);

    wdm_lock(stream);
    if (stream->share == AUDCLNT_SHAREMODE_SHARED)
        *params->freq = (UINT64)stream->fmt->nSamplesPerSec * stream->fmt->nBlockAlign;
    else
        *params->freq = stream->fmt->nSamplesPerSec;
    return wdm_unlock_result(stream, &params->result, S_OK);
}

static NTSTATUS wdm_get_position(void *args)
{
    struct get_position_params *params = args;
    struct wdm_stream *stream = handle_get_stream(params->stream);
    UINT64 *pos = params->pos;

    if (params->device)
    {
        params->result = E_NOTIMPL;
        return STATUS_SUCCESS;
    }

    wdm_lock(stream);

    /* Frames handed out minus what is still waiting, including what waveOut
     * has finished since the last timer tick */
    {
        UINT32 done = 0;
        unsigned int i;

        for (i = 0; i < NUM_WAVE_HDRS; i++)
            if (stream->hdr_frames[i] && (stream->hdrs[i].dwFlags & WHDR_DONE))
                done += stream->hdr_frames[i];
        *pos = stream->written_frames - stream->held_frames + min(done, stream->held_frames);
    }
    if (*pos < stream->last_pos_frames)
        *pos = stream->last_pos_frames;
    stream->last_pos_frames = *pos;

    if (stream->share == AUDCLNT_SHAREMODE_SHARED)
        *pos *= stream->fmt->nBlockAlign;

    if (params->qpctime)
    {
        LARGE_INTEGER stamp, freq;
        QueryPerformanceCounter(&stamp);
        QueryPerformanceFrequency(&freq);
        *params->qpctime = (stamp.QuadPart * (INT64)10000000) / freq.QuadPart;
    }

    return wdm_unlock_result(stream, &params->result, S_OK);
}

static NTSTATUS wdm_set_volumes(void *args)
{
    struct set_volumes_params *params = args;
    struct wdm_stream *stream = handle_get_stream(params->stream);
    UINT16 i;

    wdm_lock(stream);
    for (i = 0; i < stream->fmt->nChannels && i < ARRAYSIZE(stream->vols); i++)
        stream->vols[i] = params->master_volume * params->volumes[i] * params->session_volumes[i];
    stream->mute = !params->master_volume;
    wdm_unlock(stream);
    return STATUS_SUCCESS;
}

static NTSTATUS wdm_set_event_handle(void *args)
{
    struct set_event_handle_params *params = args;
    struct wdm_stream *stream = handle_get_stream(params->stream);

    wdm_lock(stream);
    if (!(stream->flags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK))
        return wdm_unlock_result(stream, &params->result, AUDCLNT_E_EVENTHANDLE_NOT_EXPECTED);
    if (stream->event)
        return wdm_unlock_result(stream, &params->result, HRESULT_FROM_WIN32(ERROR_INVALID_NAME));
    stream->event = params->event;
    return wdm_unlock_result(stream, &params->result, S_OK);
}

static NTSTATUS wdm_set_sample_rate(void *args)
{
    struct set_sample_rate_params *params = args;
    params->result = E_NOTIMPL;
    return STATUS_SUCCESS;
}

static NTSTATUS wdm_is_started(void *args)
{
    struct is_started_params *params = args;
    struct wdm_stream *stream = handle_get_stream(params->stream);

    wdm_lock(stream);
    return wdm_unlock_result(stream, &params->result, stream->playing ? S_OK : S_FALSE);
}

static NTSTATUS wdm_get_prop_value(void *args)
{
    struct get_prop_value_params *params = args;
    params->result = E_NOTIMPL;
    return STATUS_SUCCESS;
}

static NTSTATUS wdm_get_loopback_capture_device(void *args)
{
    struct get_loopback_capture_device_params *params = args;
    params->result = E_NOTIMPL;
    return STATUS_SUCCESS;
}

/* MIDI and aux stay with winmm and its own drivers */

static NTSTATUS wdm_midi_init(void *args)
{
    struct midi_init_params *params = args;
    *params->err = DRV_SUCCESS;
    return STATUS_SUCCESS;
}

static NTSTATUS wdm_midi_out_message(void *args)
{
    struct midi_out_message_params *params = args;
    if (params->notify)
        params->notify->send_notify = FALSE;
    *params->err = params->msg == MODM_GETNUMDEVS ? 0 : MMSYSERR_NOTSUPPORTED;
    return STATUS_SUCCESS;
}

static NTSTATUS wdm_midi_in_message(void *args)
{
    struct midi_in_message_params *params = args;
    if (params->notify)
        params->notify->send_notify = FALSE;
    *params->err = params->msg == MIDM_GETNUMDEVS ? 0 : MMSYSERR_NOTSUPPORTED;
    return STATUS_SUCCESS;
}

static NTSTATUS wdm_midi_notify_wait(void *args)
{
    struct midi_notify_wait_params *params = args;
    *params->quit = TRUE;
    params->notify->send_notify = FALSE;
    return STATUS_SUCCESS;
}

static NTSTATUS wdm_aux_message(void *args)
{
    struct aux_message_params *params = args;
    *params->err = params->msg == AUXDM_GETNUMDEVS ? 0 : MMSYSERR_NOTSUPPORTED;
    return STATUS_SUCCESS;
}

const unixlib_entry_t __wine_unix_call_funcs[] =
{
    wdm_process_attach,
    wdm_not_implemented,
    wdm_main_loop,
    wdm_get_endpoint_ids,
    wdm_create_stream,
    wdm_release_stream,
    wdm_start,
    wdm_stop,
    wdm_reset,
    wdm_timer_loop,
    wdm_get_render_buffer,
    wdm_release_render_buffer,
    wdm_get_capture_buffer,
    wdm_release_capture_buffer,
    wdm_is_format_supported,
    wdm_get_loopback_capture_device,
    wdm_get_mix_format,
    wdm_get_device_period,
    wdm_get_buffer_size,
    wdm_get_latency,
    wdm_get_current_padding,
    wdm_get_next_packet_size,
    wdm_get_frequency,
    wdm_get_position,
    wdm_set_volumes,
    wdm_set_event_handle,
    wdm_set_sample_rate,
    wdm_test_connect,
    wdm_is_started,
    wdm_get_prop_value,
    wdm_not_implemented,   /* midi_get_driver: no separate MIDI driver */
    wdm_midi_init,
    wdm_not_implemented,   /* midi_release */
    wdm_midi_out_message,
    wdm_midi_in_message,
    wdm_midi_notify_wait,
    wdm_aux_message,
};

C_ASSERT(sizeof(__wine_unix_call_funcs) / sizeof(__wine_unix_call_funcs[0]) == funcs_count);

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, void *reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(instance);
    return TRUE;
}
