#ifndef AUDIO_CAPTURE_H
#define AUDIO_CAPTURE_H

#include <cstddef>

namespace realtime_asr {

class AudioCapture {
public:
    AudioCapture();
    ~AudioCapture();
    
    /**
     * 初始化音频捕获设备
     * @param sample_rate 采样率，默认16000
     * @param channels 声道数，默认1（单声道）
     * @param bits_per_sample 位深度，默认16
     * @return 成功返回0，失败返回-1
     */
    int init(int sample_rate = 16000, int channels = 1, int bits_per_sample = 16);
    
    /**
     * 读取音频帧
     * @param buffer 输出缓冲区
     * @param buffer_size 缓冲区大小
     * @param bytes_read 实际读取的字节数
     * @return 成功返回0，失败返回-1
     */
    int ReadAudioFrame(char* buffer, size_t buffer_size, size_t* bytes_read);
    
    /**
     * 关闭音频捕获设备
     */
    void close();
    
private:
    bool initialized_;
    int sample_rate_;
    int channels_;
    int bits_per_sample_;
    void* handle_;
};

}

#endif // AUDIO_CAPTURE_H
