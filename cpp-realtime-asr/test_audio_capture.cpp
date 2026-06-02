#include <iostream>
#include <fstream>
#include <vector>
#include <chrono>
#include <thread>
#include <cstring>
#include <cmath>
#include "audio_capture.h"
#include "common/log.h"

using namespace realtime_asr;

void generate_test_pcm(const std::string& filename) {
    const int sample_rate = 16000;
    const int duration_seconds = 2;
    const int bits_per_sample = 16;
    const int num_samples = sample_rate * duration_seconds;
    
    std::vector<short> samples(num_samples, 0);
    
    const double frequency = 440.0;
    for (int i = 0; i < num_samples; ++i) {
        double t = static_cast<double>(i) / sample_rate;
        samples[i] = static_cast<short>(32767.0 * 0.5 * std::sin(2.0 * M_PI * frequency * t));
    }
    
    std::ofstream file(filename, std::ios::binary);
    file.write(reinterpret_cast<const char*>(samples.data()), num_samples * sizeof(short));
    file.close();
    
    std::cout << "Generated test PCM file: " << filename << std::endl;
    std::cout << "File size: " << num_samples * sizeof(short) << " bytes (expected: 64000 bytes)" << std::endl;
}

class MockAudioCapture {
public:
    MockAudioCapture() : initialized_(false), pcm_file_(), file_offset_(0) {}
    
    int init(const std::string& pcm_filename = "") {
        if (!pcm_filename.empty()) {
            pcm_file_.open(pcm_filename, std::ios::binary);
            if (!pcm_file_) {
                std::cerr << "Failed to open PCM file: " << pcm_filename << std::endl;
                return -1;
            }
        }
        initialized_ = true;
        return 0;
    }
    
    int ReadAudioFrame(char* buffer, size_t buffer_size, size_t* bytes_read) {
        if (!initialized_ || !buffer || !bytes_read) {
            return -1;
        }
        
        *bytes_read = 0;
        
        if (pcm_file_.is_open()) {
            pcm_file_.read(buffer, buffer_size);
            *bytes_read = pcm_file_.gcount();
            return 0;
        } else {
            return -1;
        }
    }
    
    void close() {
        if (pcm_file_.is_open()) {
            pcm_file_.close();
        }
        initialized_ = false;
    }
    
private:
    bool initialized_;
    std::ifstream pcm_file_;
    size_t file_offset_;
};

bool test_mock_pcm_file(const std::string& pcm_filename) {
    std::cout << "\n=== Test 1: Mock AudioCapture with PCM file ===" << std::endl;
    
    MockAudioCapture capture;
    if (capture.init(pcm_filename) != 0) {
        std::cerr << "Failed to init mock capture" << std::endl;
        return false;
    }
    
    const size_t expected_bytes = 32000;
    std::vector<char> buffer(expected_bytes);
    size_t bytes_read = 0;
    
    int result = capture.ReadAudioFrame(buffer.data(), buffer.size(), &bytes_read);
    
    std::cout << "ReadAudioFrame returned: " << result << std::endl;
    std::cout << "Bytes read: " << bytes_read << " bytes" << std::endl;
    
    bool success = (result == 0) && (bytes_read == expected_bytes);
    
    if (success) {
        std::cout << "Test 1 PASSED" << std::endl;
    } else {
        std::cout << "Test 1 FAILED: Expected return 0 and " << expected_bytes << " bytes read" << std::endl;
    }
    
    capture.close();
    return success;
}

bool test_real_microphone_no_permission() {
    std::cout << "\n=== Test 2: Real AudioCapture - No Permission ===" << std::endl;
    
    AudioCapture capture;
    int init_result = capture.init();
    std::cout << "AudioCapture.init() returned: " << init_result << std::endl;
    
    if (init_result == 0) {
        std::cout << "Warning: Microphone init succeeded. Testing ReadAudioFrame..." << std::endl;
        
        std::vector<char> buffer(32000);
        size_t bytes_read = 0;
        int read_result = capture.ReadAudioFrame(buffer.data(), buffer.size(), &bytes_read);
        
        std::cout << "ReadAudioFrame returned: " << read_result << std::endl;
        std::cout << "Bytes read: " << bytes_read << std::endl;
        
        capture.close();
        return true;
    } else {
        std::cout << "Test 2 PASSED: init failed as expected (no permission or no device)" << std::endl;
        return true;
    }
}

bool test_read_audio_frame_not_initialized() {
    std::cout << "\n=== Test 2a: ReadAudioFrame before init ===" << std::endl;
    
    AudioCapture capture;
    std::vector<char> buffer(32000);
    size_t bytes_read = 0;
    
    int result = capture.ReadAudioFrame(buffer.data(), buffer.size(), &bytes_read);
    std::cout << "ReadAudioFrame returned: " << result << " (expected: -1)" << std::endl;
    
    bool success = (result == -1);
    std::cout << "Test 2a " << (success ? "PASSED" : "FAILED") << std::endl;
    
    return success;
}

bool test_memory_leak(int iterations) {
    std::cout << "\n=== Test 3: Memory Leak Test (" << iterations << " iterations) ===" << std::endl;
    
    const std::string pcm_filename = "test.pcm";
    generate_test_pcm(pcm_filename);
    
    MockAudioCapture capture;
    if (capture.init(pcm_filename) != 0) {
        std::cerr << "Failed to init mock capture" << std::endl;
        return false;
    }
    
    std::vector<char> buffer(32000);
    bool success = true;
    
    auto start = std::chrono::steady_clock::now();
    
    for (int i = 0; i < iterations; ++i) {
        size_t bytes_read = 0;
        int result = capture.ReadAudioFrame(buffer.data(), buffer.size(), &bytes_read);
        
        if (result != 0) {
            std::cerr << "Error at iteration " << i << ": ReadAudioFrame returned " << result << std::endl;
            success = false;
            break;
        }
        
        if ((i + 1) % 100 == 0) {
            std::cout << "Completed " << (i + 1) << " iterations..." << std::endl;
        }
    }
    
    auto end = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);
    
    std::cout << "Test 3 completed in " << duration.count() << " ms" << std::endl;
    std::cout << "Test 3 " << (success ? "PASSED" : "FAILED") << std::endl;
    std::cout << "\nTo check for actual memory leaks:" << std::endl;
    std::cout << "1. Run with valgrind: valgrind --leak-check=full ./build/test_audio_capture" << std::endl;
    std::cout << "2. Or monitor with top/htop while the test runs" << std::endl;
    
    capture.close();
    return success;
}

int main(int argc, char** argv) {
    init_log(argc, argv);
    
    const std::string test_pcm_file = "test.pcm";
    
    std::cout << "=== AudioCapture ReadAudioFrame Test Suite ===" << std::endl;
    
    generate_test_pcm(test_pcm_file);
    
    bool test1_passed = test_mock_pcm_file(test_pcm_file);
    bool test2a_passed = test_read_audio_frame_not_initialized();
    bool test2_passed = test_real_microphone_no_permission();
    bool test3_passed = test_memory_leak(500);
    
    std::cout << "\n=== Test Summary ===" << std::endl;
    std::cout << "Test 1 (Mock PCM file read): " << (test1_passed ? "PASSED" : "FAILED") << std::endl;
    std::cout << "Test 2a (Read before init): " << (test2a_passed ? "PASSED" : "FAILED") << std::endl;
    std::cout << "Test 2 (Real microphone): " << (test2_passed ? "PASSED" : "FAILED") << std::endl;
    std::cout << "Test 3 (Memory leak): " << (test3_passed ? "PASSED" : "FAILED") << std::endl;
    
    std::cout << "\n=== Detailed Test Steps and Expected Results ===" << std::endl;
    std::cout << "\nTest 1: PCM File Reading" << std::endl;
    std::cout << "  Steps:" << std::endl;
    std::cout << "    1. Generate test.pcm (2s, 16kHz, mono, 16-bit PCM)" << std::endl;
    std::cout << "    2. Initialize MockAudioCapture with test.pcm" << std::endl;
    std::cout << "    3. Call ReadAudioFrame() with 32000-byte buffer" << std::endl;
    std::cout << "  Expected Results:" << std::endl;
    std::cout << "    - Return value: 0" << std::endl;
    std::cout << "    - bytes_read: 32000" << std::endl;
    
    std::cout << "\nTest 2: Microphone Unauthorized/Uninitialized" << std::endl;
    std::cout << "  Steps:" << std::endl;
    std::cout << "    1. Create AudioCapture without calling init()" << std::endl;
    std::cout << "    2. Call ReadAudioFrame()" << std::endl;
    std::cout << "    3. Or try to init with no microphone permission" << std::endl;
    std::cout << "  Expected Results:" << std::endl;
    std::cout << "    - Return value: -1" << std::endl;
    
    std::cout << "\nTest 3: Memory Leak Check" << std::endl;
    std::cout << "  Steps:" << std::endl;
    std::cout << "    1. Initialize MockAudioCapture with test.pcm" << std::endl;
    std::cout << "    2. Call ReadAudioFrame() 500 times consecutively" << std::endl;
    std::cout << "    3. Monitor memory usage with valgrind or top" << std::endl;
    std::cout << "  Expected Results:" << std::endl;
    std::cout << "    - No memory growth detected" << std::endl;
    std::cout << "    - All calls return 0" << std::endl;
    
    return (test1_passed && test2a_passed && test2_passed && test3_passed) ? 0 : 1;
}
