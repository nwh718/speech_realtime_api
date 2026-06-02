#include "audio_capture.h"
#include <iostream>
#include <cstring>
#include <fstream>

#ifdef __linux__
#include <alsa/asoundlib.h>
#elif _WIN32
#include <windows.h>
#include <mmsystem.h>
#endif

namespace realtime_asr {

AudioCapture::AudioCapture() 
    : initialized_(false)
    , sample_rate_(16000)
    , channels_(1)
    , bits_per_sample_(16)
    , handle_(nullptr) {
}

AudioCapture::~AudioCapture() {
    close();
}

int AudioCapture::init(int sample_rate, int channels, int bits_per_sample) {
    sample_rate_ = sample_rate;
    channels_ = channels;
    bits_per_sample_ = bits_per_sample;

#ifdef __linux__
    int err;
    snd_pcm_t* pcm_handle = nullptr;
    
    if ((err = snd_pcm_open(&pcm_handle, "default", SND_PCM_STREAM_CAPTURE, 0)) < 0) {
        std::cerr << "Cannot open audio device: " << snd_strerror(err) << std::endl;
        return -1;
    }
    
    snd_pcm_hw_params_t* params;
    snd_pcm_hw_params_alloca(&params);
    snd_pcm_hw_params_any(pcm_handle, params);
    
    if ((err = snd_pcm_hw_params_set_access(pcm_handle, params, SND_PCM_ACCESS_RW_INTERLEAVED)) < 0) {
        std::cerr << "Cannot set access type: " << snd_strerror(err) << std::endl;
        snd_pcm_close(pcm_handle);
        return -1;
    }
    
    if ((err = snd_pcm_hw_params_set_format(pcm_handle, params, SND_PCM_FORMAT_S16_LE)) < 0) {
        std::cerr << "Cannot set format: " << snd_strerror(err) << std::endl;
        snd_pcm_close(pcm_handle);
        return -1;
    }
    
    if ((err = snd_pcm_hw_params_set_rate_near(pcm_handle, params, (unsigned int*)&sample_rate_, 0)) < 0) {
        std::cerr << "Cannot set sample rate: " << snd_strerror(err) << std::endl;
        snd_pcm_close(pcm_handle);
        return -1;
    }
    
    if ((err = snd_pcm_hw_params_set_channels(pcm_handle, params, channels_)) < 0) {
        std::cerr << "Cannot set channels: " << snd_strerror(err) << std::endl;
        snd_pcm_close(pcm_handle);
        return -1;
    }
    
    if ((err = snd_pcm_hw_params(pcm_handle, params)) < 0) {
        std::cerr << "Cannot set parameters: " << snd_strerror(err) << std::endl;
        snd_pcm_close(pcm_handle);
        return -1;
    }
    
    handle_ = pcm_handle;
    initialized_ = true;
    return 0;
#elif _WIN32
    WAVEFORMATEX wfx;
    memset(&wfx, 0, sizeof(WAVEFORMATEX));
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = channels_;
    wfx.nSamplesPerSec = sample_rate_;
    wfx.wBitsPerSample = bits_per_sample_;
    wfx.nBlockAlign = (wfx.nChannels * wfx.wBitsPerSample) / 8;
    wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;
    
    HWAVEIN hWaveIn;
    MMRESULT result = waveInOpen(&hWaveIn, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL);
    if (result != MMSYSERR_NOERROR) {
        std::cerr << "Cannot open audio device: " << result << std::endl;
        return -1;
    }
    
    handle_ = hWaveIn;
    initialized_ = true;
    return 0;
#else
    initialized_ = false;
    return -1;
#endif
}

int AudioCapture::ReadAudioFrame(char* buffer, size_t buffer_size, size_t* bytes_read) {
    if (!initialized_ || !buffer || !bytes_read) {
        return -1;
    }
    
    *bytes_read = 0;

#ifdef __linux__
    snd_pcm_t* pcm_handle = static_cast<snd_pcm_t*>(handle_);
    snd_pcm_sframes_t frames = snd_pcm_readi(pcm_handle, buffer, buffer_size / (channels_ * bits_per_sample_ / 8));
    
    if (frames < 0) {
        frames = snd_pcm_recover(pcm_handle, frames, 0);
    }
    
    if (frames < 0) {
        std::cerr << "Error reading audio: " << snd_strerror(frames) << std::endl;
        return -1;
    }
    
    *bytes_read = frames * channels_ * bits_per_sample_ / 8;
    return 0;
#elif _WIN32
    HWAVEIN hWaveIn = static_cast<HWAVEIN>(handle_);
    WAVEHDR whdr;
    memset(&whdr, 0, sizeof(WAVEHDR));
    whdr.lpData = buffer;
    whdr.dwBufferLength = buffer_size;
    
    MMRESULT result = waveInPrepareHeader(hWaveIn, &whdr, sizeof(WAVEHDR));
    if (result != MMSYSERR_NOERROR) {
        return -1;
    }
    
    result = waveInAddBuffer(hWaveIn, &whdr, sizeof(WAVEHDR));
    if (result != MMSYSERR_NOERROR) {
        waveInUnprepareHeader(hWaveIn, &whdr, sizeof(WAVEHDR));
        return -1;
    }
    
    result = waveInStart(hWaveIn);
    if (result != MMSYSERR_NOERROR) {
        waveInUnprepareHeader(hWaveIn, &whdr, sizeof(WAVEHDR));
        return -1;
    }
    
    while (!(whdr.dwFlags & WHDR_DONE)) {
        Sleep(10);
    }
    
    waveInStop(hWaveIn);
    waveInUnprepareHeader(hWaveIn, &whdr, sizeof(WAVEHDR));
    
    *bytes_read = whdr.dwBytesRecorded;
    return 0;
#else
    return -1;
#endif
}

void AudioCapture::close() {
    if (!initialized_) {
        return;
    }

#ifdef __linux__
    if (handle_) {
        snd_pcm_close(static_cast<snd_pcm_t*>(handle_));
        handle_ = nullptr;
    }
#elif _WIN32
    if (handle_) {
        waveInClose(static_cast<HWAVEIN>(handle_));
        handle_ = nullptr;
    }
#endif
    
    initialized_ = false;
}

}
