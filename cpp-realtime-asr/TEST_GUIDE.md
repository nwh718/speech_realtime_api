# ReadAudioFrame 函数测试指南

## 概述

本测试指南针对 `audio_capture.cpp` 中的 `ReadAudioFrame` 函数设计了三个测试场景：
1. 2秒 16kHz 单声道 PCM 文件读取测试
2. 麦克风未授权场景测试
3. 内存泄漏测试（连续调用500次）

## 编译测试程序

### 前置条件

- Linux: 需要安装 `libasound2-dev`（ALSA 开发库）
  ```bash
  sudo apt-get install libasound2-dev
  ```

### 编译步骤

1. 进入 `cpp-realtime-asr` 目录：
   ```bash
   cd /app/speech_realtime_api/cpp-realtime-asr
   ```

2. 创建并进入构建目录：
   ```bash
   mkdir -p build && cd build
   ```

3. 运行 CMake 配置：
   ```bash
   cmake ..
   ```

4. 编译测试程序：
   ```bash
   make test_audio_capture
   ```

## 测试场景详解

### 测试场景 1：2秒 PCM 文件读取测试

**目的**：验证 `ReadAudioFrame` 能正确处理标准的 PCM 音频输入。

**测试步骤**：
1. 运行测试程序：
   ```bash
   ./test_audio_capture
   ```

2. 观察测试输出，检查 Test 1 的结果。

**预期结果**：
- 生成的 test.pcm 文件大小应为 **64000 字节**（2秒 × 16000采样/秒 × 2字节/采样）
- 程序应输出 `Test 1 PASSED`
- 实际读取的字节数应与文件大小一致

---

### 测试场景 2：麦克风未授权场景

**目的**：验证在没有麦克风权限时，程序能正确处理错误。

**测试步骤**（Linux）：
1. 确保没有麦克风访问权限（可以在容器环境或没有麦克风设备的系统上测试）
2. 运行测试程序：
   ```bash
   ./test_audio_capture
   ```
3. 观察 Test 2 的输出。

**测试步骤**（真实 Linux 系统）：
1. 临时禁用音频设备：
   ```bash
   sudo chmod 000 /dev/snd/*
   ```
2. 运行测试程序
3. 恢复权限：
   ```bash
   sudo chmod 660 /dev/snd/*
   ```

**预期结果**：
- `AudioCapture.init()` 应返回 **-1**（失败）
- `ReadAudioFrame` 应返回 **-1**
- 程序应输出 `Test 2 PASSED`

---

### 测试场景 3：内存泄漏测试（500次连续调用）

**目的**：验证连续多次调用 `ReadAudioFrame` 后不会发生内存泄漏。

**测试方法 1：使用 valgrind**（推荐）

1. 使用 valgrind 运行测试：
   ```bash
   valgrind --leak-check=full --show-leak-kinds=all ./test_audio_capture
   ```

2. 观察 valgrind 的输出报告。

**预期结果**：
- `definitely lost` 字节数应为 **0**
- `indirectly lost` 字节数应为 **0**
- 程序应完成 500 次迭代并输出 `Test 3 PASSED`

**测试方法 2：使用 top 监控**

1. 在一个终端运行：
   ```bash
   top -p $(pgrep -f test_audio_capture)
   ```

2. 在另一个终端运行测试程序。

3. 观察内存使用情况（RES 列）。

**预期结果**：
- 内存使用量应该保持稳定，不应持续增长

---

## 完整测试运行示例

```bash
# 进入构建目录
cd /app/speech_realtime_api/cpp-realtime-asr/build

# 运行基本测试
./test_audio_capture

# 使用 valgrind 进行内存泄漏检测
valgrind --leak-check=full ./test_audio_capture
```

## 测试输出示例

```
Generated test PCM file: test.pcm
File size: 64000 bytes

=== Test 1: Read PCM file ===
PCM file size: 64000 bytes
Expected size: 2 * 16000 * 2 = 64000 bytes
Test 1 PASSED

=== Test 2: Microphone no permission ===
AudioCapture.init() returned: -1
Test 2 PASSED (init failed as expected)

=== Test 3: Memory leak test (500 iterations) ===
Generated test PCM file: test.pcm
File size: 64000 bytes
Completed 100 iterations...
Completed 200 iterations...
Completed 300 iterations...
Completed 400 iterations...
Completed 500 iterations...
Test 3 completed in 150 ms
Test 3 PASSED
Note: To check for actual memory leaks, run with valgrind or use system monitoring tools

=== Summary ===
Test 1 (PCM file read): PASSED
Test 2 (Microphone permission): PASSED
Test 3 (Memory leak): PASSED
```

## 故障排除

### 编译错误：找不到 asoundlib.h

**解决方法**：安装 ALSA 开发库
```bash
sudo apt-get install libasound2-dev
```

### 麦克风初始化失败但设备正常

**检查**：
1. 确认音频设备权限：`ls -l /dev/snd/`
2. 确认用户在 audio 组中：`groups`
3. 如果不在，添加用户：`sudo usermod -a -G audio $USER`，然后重新登录

### valgrind 报告仍有内存泄漏

**注意事项**：
- 某些系统库（如 ALSA、pthread）可能会有少量 "still reachable" 的内存，这通常不是问题
- 重点关注 "definitely lost" 和 "indirectly lost" 的内存
