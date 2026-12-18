#include "sounds.h"

#include <QDateTime>
#include <QFile>
#include <algorithm>
#include <cstring>

namespace {
constexpr int kRate = 48000;
constexpr size_t kMaxVoices = 6;
constexpr int kIdleCloseMs = 4000;
// the same sound again within this time is skipped (a pointer swept over the shelf would otherwise rattle)
constexpr qint64 kRepeatMs = 45;
}

Sounds::Sounds(QObject *parent) : QObject(parent) {
    m_idle.setSingleShot(true);
    m_idle.setInterval(kIdleCloseMs);
    connect(&m_idle, &QTimer::timeout, this, &Sounds::closeIfQuiet);
}

Sounds::~Sounds() {
    if (m_device)
        SDL_CloseAudioDevice(m_device);
    if (m_sdl == 1)
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

const std::vector<float> *Sounds::sound(const QString &name) {
    auto it = m_pcm.find(name);
    if (it != m_pcm.end())
        return it->empty() ? nullptr : &*it;
    std::vector<float> &pcm = m_pcm[name];   // stays empty if the file can't be read: asked once only
    QFile f(QStringLiteral(":/sounds/%1.wav").arg(name));
    if (!f.open(QIODevice::ReadOnly))
        return nullptr;
    const QByteArray bytes = f.readAll();
    SDL_AudioSpec spec;
    Uint8 *buf = nullptr;
    Uint32 len = 0;
    if (!SDL_LoadWAV_RW(SDL_RWFromConstMem(bytes.constData(), int(bytes.size())), 1, &spec, &buf, &len))
        return nullptr;
    if (spec.format == AUDIO_S16LSB && spec.channels == 1 && spec.freq == kRate) {
        pcm.resize(len / 2);
        for (size_t i = 0; i < pcm.size(); i++) {
            Sint16 s;
            std::memcpy(&s, buf + 2 * i, 2);
            pcm[i] = s / 32768.0f;
        }
    } else {
        qWarning("Game Shelf: sound %s is not 48 kHz mono 16-bit", qPrintable(name));
    }
    SDL_FreeWAV(buf);
    return pcm.empty() ? nullptr : &pcm;
}

bool Sounds::openDevice() {
    if (m_device)
        return true;
    if (m_sdl == 0) {
        SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");   // the shelf must still close on SIGTERM / SIGINT
        SDL_SetHint(SDL_HINT_AUDIO_DEVICE_APP_NAME, "Game Shelf");
        SDL_SetHint(SDL_HINT_AUDIO_DEVICE_STREAM_NAME, "Interface sounds");
        m_sdl = SDL_InitSubSystem(SDL_INIT_AUDIO) == 0 ? 1 : -1;
        if (m_sdl < 0)
            qWarning("Game Shelf: no audio for interface sounds (%s)", SDL_GetError());
    }
    if (m_sdl < 0)
        return false;
    SDL_AudioSpec want{}, have{};
    want.freq = kRate;
    want.format = AUDIO_F32SYS;
    want.channels = 2;
    want.samples = 512;   // ~11 ms: a hover sound comes with the pointer, not after it
    want.callback = &Sounds::callback;
    want.userdata = this;
    // SDL converts if the system wants another rate or format; only the channel count may change here
    m_device = SDL_OpenAudioDevice(nullptr, 0, &want, &have, SDL_AUDIO_ALLOW_CHANNELS_CHANGE);
    if (!m_device) {
        qWarning("Game Shelf: could not open audio for interface sounds (%s)", SDL_GetError());
        return false;
    }
    m_channels = have.channels;
    SDL_PauseAudioDevice(m_device, 0);
    return true;
}

void Sounds::play(const QString &name, qreal volume) {
    if (volume <= 0)
        return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - m_lastPlayed.value(name, 0) < kRepeatMs)
        return;
    m_lastPlayed[name] = now;
    const std::vector<float> *pcm = sound(name);
    if (!pcm || !openDevice())
        return;
    SDL_LockAudioDevice(m_device);
    if (m_voices.size() >= kMaxVoices)
        m_voices.erase(m_voices.begin());   // the oldest gives way
    m_voices.push_back({pcm, 0, float(qBound(0.0, volume, 1.0))});
    SDL_UnlockAudioDevice(m_device);
    m_idle.start();
}

void Sounds::closeIfQuiet() {
    if (!m_device)
        return;
    SDL_LockAudioDevice(m_device);
    const bool busy = !m_voices.empty();
    SDL_UnlockAudioDevice(m_device);
    if (busy) {
        m_idle.start();
        return;
    }
    SDL_CloseAudioDevice(m_device);
    m_device = 0;
}

void Sounds::callback(void *self, Uint8 *stream, int len) {
    auto *s = static_cast<Sounds *>(self);
    s->mix(reinterpret_cast<float *>(stream), len / int(sizeof(float)) / s->m_channels);
}

void Sounds::mix(float *out, int frames) {
    std::memset(out, 0, size_t(frames) * size_t(m_channels) * sizeof(float));
    for (Voice &v : m_voices) {
        const std::vector<float> &pcm = *v.pcm;
        const int n = int(std::min<size_t>(size_t(frames), pcm.size() - v.pos));
        for (int i = 0; i < n; i++) {
            const float x = pcm[v.pos + i] * v.gain;
            for (int c = 0; c < m_channels; c++)
                out[i * m_channels + c] += x;
        }
        v.pos += size_t(n);
    }
    for (int i = 0; i < frames * m_channels; i++)
        out[i] = out[i] > 1.f ? 1.f : out[i] < -1.f ? -1.f : out[i];
    m_voices.erase(std::remove_if(m_voices.begin(), m_voices.end(), [](const Voice &v) { return v.pos >= v.pcm->size(); }),
                   m_voices.end());
}
