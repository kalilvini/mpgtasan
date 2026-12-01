#pragma once
// Android voice devices: AAudio streams at 16 kHz mono int16 (the device's own rate and layout are converted here).
// The device callbacks only move samples through lock-free rings; the audio thread does the rest. Included by
// Voice.cpp under __ANDROID__ only.
#include <aaudio/AAudio.h>
#include <jni.h>
#include <dlfcn.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <mod/iaml.h>

namespace coop::voice::android {

constexpr int kDeviceRate = 16000;

// Whether the player allowed the app to record audio. The stock APK does not declare RECORD_AUDIO, so this stays
// false unless the APK is rebuilt with the permission.
inline bool RecordAudioGranted() {
    JavaVM* vm = aml->GetJavaVM();
    jobject ctx = aml->GetCurrentContext();
    if (!vm || !ctx) return false;
    JNIEnv* env = nullptr;
    bool attached = false;
    if (vm->GetEnv((void**)&env, JNI_VERSION_1_6) != JNI_OK) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return false;
        attached = true;
    }
    bool granted = false;
    jclass cls = env->GetObjectClass(ctx);
    jmethodID check = env->GetMethodID(cls, "checkSelfPermission", "(Ljava/lang/String;)I");
    if (check) {
        jstring perm = env->NewStringUTF("android.permission.RECORD_AUDIO");
        granted = env->CallIntMethod(ctx, check, perm) == 0;  // PackageManager.PERMISSION_GRANTED
        env->DeleteLocalRef(perm);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(cls);
    if (attached) vm->DetachCurrentThread();
    return granted;
}

// Single-producer single-consumer ring of mono int16 samples at the device's rate.
class Ring {
public:
    static constexpr size_t kCap = 1 << 15;  // 2 s at 16 kHz

    size_t Write(const int16_t* s, size_t n) {
        size_t w = m_w.load(std::memory_order_relaxed), r = m_r.load(std::memory_order_acquire);
        n = std::min(n, kCap - (w - r));
        for (size_t i = 0; i < n; ++i) m_buf[(w + i) & kMask] = s[i];
        m_w.store(w + n, std::memory_order_release);
        return n;
    }
    size_t Read(int16_t* d, size_t n) {
        size_t r = m_r.load(std::memory_order_relaxed), w = m_w.load(std::memory_order_acquire);
        n = std::min(n, w - r);
        for (size_t i = 0; i < n; ++i) d[i] = m_buf[(r + i) & kMask];
        m_r.store(r + n, std::memory_order_release);
        return n;
    }
    size_t Size() const { return m_w.load(std::memory_order_acquire) - m_r.load(std::memory_order_acquire); }
    void Reset() {  // no stream is running
        m_w.store(0);
        m_r.store(0);
    }

private:
    static constexpr size_t kMask = kCap - 1;
    int16_t m_buf[kCap] = {};
    std::atomic<size_t> m_w{0}, m_r{0};
};

// Streaming linear resampler; the output of input sample i sits at its time t in [0, 1) between samples i-1 and i.
class Resampler {
public:
    Resampler() = default;
    Resampler(double inRate, double outRate) : m_step(inRate / outRate) {}
    void Process(const int16_t* in, size_t n, std::vector<int16_t>& out) {
        for (size_t i = 0; i < n; ++i) {
            double s = in[i];
            while (m_t < 1.0) {
                out.push_back((int16_t)std::lround(m_prev + (s - m_prev) * m_t));
                m_t += m_step;
            }
            m_t -= 1.0;
            m_prev = s;
        }
    }

private:
    double m_step = 1.0, m_t = 0.0, m_prev = 0.0;
};

inline int16_t ToI16(float f) { return (int16_t)std::clamp(f * 32768.0f, -32768.0f, 32767.0f); }

inline aaudio_result_t OpenStream(aaudio_direction_t dir, AAudioStream** out, AAudioStream_dataCallback cb, void* user,
                                  bool input) {
    AAudioStreamBuilder* b = nullptr;
    aaudio_result_t r = AAudio_createStreamBuilder(&b);
    if (r != AAUDIO_OK) return r;
    AAudioStreamBuilder_setDirection(b, dir);
    AAudioStreamBuilder_setSampleRate(b, kDeviceRate);
    AAudioStreamBuilder_setChannelCount(b, 1);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    // API 28 setters, looked up at run time: the build targets 26, and older devices do not have them
    using SetFn = void (*)(AAudioStreamBuilder*, int32_t);
    if (input) {
        if (auto f = (SetFn)dlsym(RTLD_DEFAULT, "AAudioStreamBuilder_setInputPreset")) f(b, AAUDIO_INPUT_PRESET_VOICE_RECOGNITION);
    } else {
        if (auto f = (SetFn)dlsym(RTLD_DEFAULT, "AAudioStreamBuilder_setUsage")) f(b, AAUDIO_USAGE_GAME);
        if (auto f = (SetFn)dlsym(RTLD_DEFAULT, "AAudioStreamBuilder_setContentType")) f(b, AAUDIO_CONTENT_TYPE_SPEECH);
    }
    AAudioStreamBuilder_setDataCallback(b, cb, user);
    r = AAudioStreamBuilder_openStream(b, out);
    AAudioStreamBuilder_delete(b);
    return r;
}

// The microphone: the input callback fills a ring; Drain() gives 16 kHz samples to the audio thread.
class Mic {
public:
    Mic() = default;
    Mic(const Mic&) = delete;
    Mic& operator=(const Mic&) = delete;
    ~Mic() { Close(); }

    bool Alive() const {
        if (!m_stream) return false;
        aaudio_stream_state_t s = AAudioStream_getState(m_stream);
        return s == AAUDIO_STREAM_STATE_STARTING || s == AAUDIO_STREAM_STATE_STARTED;
    }

    bool Open() {
        Close();
        m_ring.Reset();
        m_overflow = false;
        if (OpenStream(AAUDIO_DIRECTION_INPUT, &m_stream, &Mic::OnData, this, true) != AAUDIO_OK) {
            m_stream = nullptr;
            return false;
        }
        m_ch = AAudioStream_getChannelCount(m_stream);
        m_float = AAudioStream_getFormat(m_stream) == AAUDIO_FORMAT_PCM_FLOAT;
        m_res = Resampler(AAudioStream_getSampleRate(m_stream), kDeviceRate);
        if (AAudioStream_requestStart(m_stream) != AAUDIO_OK) {
            Close();
            return false;
        }
        return true;
    }

    void Close() {
        if (!m_stream) return;
        AAudioStream_requestStop(m_stream);
        AAudioStream_close(m_stream);
        m_stream = nullptr;
    }

    // audio thread: appends the 16 kHz samples captured since the last call; true if some were dropped
    bool Drain(std::vector<int16_t>& out) {
        int16_t buf[512];
        for (size_t n; (n = m_ring.Read(buf, 512)) > 0;) m_res.Process(buf, n, out);
        return m_overflow.exchange(false);
    }

private:
    static aaudio_data_callback_result_t OnData(AAudioStream*, void* user, void* data, int32_t frames) {
        return static_cast<Mic*>(user)->Fill(data, frames);
    }
    aaudio_data_callback_result_t Fill(void* data, int32_t frames) {  // device thread: no blocking, no allocation
        int16_t tmp[512];
        for (int32_t done = 0; done < frames;) {
            int32_t n = std::min<int32_t>(frames - done, 512);
            for (int32_t j = 0; j < n; ++j) {  // the first channel of each frame
                size_t idx = (size_t)(done + j) * m_ch;
                tmp[j] = m_float ? ToI16(((const float*)data)[idx]) : ((const int16_t*)data)[idx];
            }
            if (m_ring.Write(tmp, n) < (size_t)n) m_overflow = true;
            done += n;
        }
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }

    AAudioStream* m_stream = nullptr;
    int m_ch = 1;
    bool m_float = false;
    Resampler m_res;
    Ring m_ring;
    std::atomic<bool> m_overflow{false};
};

// The speaker: the audio thread pushes 16 kHz samples; the output callback takes device-rate ones from a ring.
class Speaker {
public:
    Speaker() = default;
    Speaker(const Speaker&) = delete;
    Speaker& operator=(const Speaker&) = delete;
    ~Speaker() { Close(); }

    bool Alive() const {
        if (!m_stream) return false;
        aaudio_stream_state_t s = AAudioStream_getState(m_stream);
        return s == AAUDIO_STREAM_STATE_STARTING || s == AAUDIO_STREAM_STATE_STARTED;
    }

    bool Open() {
        Close();
        m_ring.Reset();
        if (OpenStream(AAUDIO_DIRECTION_OUTPUT, &m_stream, &Speaker::OnData, this, false) != AAUDIO_OK) {
            m_stream = nullptr;
            return false;
        }
        m_ch = AAudioStream_getChannelCount(m_stream);
        m_float = AAudioStream_getFormat(m_stream) == AAUDIO_FORMAT_PCM_FLOAT;
        m_rate = AAudioStream_getSampleRate(m_stream);
        m_res = Resampler(kDeviceRate, m_rate);
        if (AAudioStream_requestStart(m_stream) != AAUDIO_OK) {
            Close();
            return false;
        }
        return true;
    }

    void Close() {
        if (!m_stream) return;
        AAudioStream_requestStop(m_stream);
        AAudioStream_close(m_stream);
        m_stream = nullptr;
    }

    // audio thread: queues 16 kHz samples for the device
    void Push(const int16_t* s, size_t n) {
        m_scratch.clear();
        m_res.Process(s, n, m_scratch);
        m_ring.Write((const int16_t*)m_scratch.data(), m_scratch.size());  // a full ring drops the rest
    }

    // how much the device still has to play, in ms
    double QueuedMs() const { return m_ring.Size() * 1000.0 / m_rate; }

private:
    static aaudio_data_callback_result_t OnData(AAudioStream*, void* user, void* data, int32_t frames) {
        return static_cast<Speaker*>(user)->Fill(data, frames);
    }
    aaudio_data_callback_result_t Fill(void* data, int32_t frames) {  // device thread: no blocking, no allocation
        int16_t tmp[512];
        for (int32_t done = 0; done < frames;) {
            int32_t n = std::min<int32_t>(frames - done, 512);
            size_t got = m_ring.Read(tmp, n);
            std::fill(tmp + got, tmp + n, int16_t(0));  // an underrun plays silence
            for (int32_t j = 0; j < n; ++j)
                for (int c = 0; c < m_ch; ++c) {
                    size_t idx = (size_t)(done + j) * m_ch + c;
                    if (m_float) ((float*)data)[idx] = tmp[j] / 32768.0f;
                    else ((int16_t*)data)[idx] = tmp[j];
                }
            done += n;
        }
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }

    AAudioStream* m_stream = nullptr;
    int m_ch = 1;
    int m_rate = kDeviceRate;
    bool m_float = false;
    Resampler m_res;
    Ring m_ring;
    std::vector<int16_t> m_scratch;
};

}  // namespace coop::voice::android
