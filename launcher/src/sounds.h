#pragma once

#include <QHash>
#include <QObject>
#include <QTimer>
#include <vector>

#include <SDL.h>

// Game Shelf's interface sounds (hover, a case lifted off the shelf, opened, closed), through SDL's audio: SDL already
// travels with Game Shelf for controllers, so this needs no extra library. The sounds are made by tools/make-sounds.py
// and built into the program (src/sounds). The audio device is opened at the first sound and closed again after a few
// quiet seconds, so Game Shelf holds no sound stream while a game plays. If there is no audio, play() does nothing.
class Sounds : public QObject {
    Q_OBJECT

public:
    explicit Sounds(QObject *parent = nullptr);
    ~Sounds() override;

    // name: hover, lift, open, close. volume 0..1.
    Q_INVOKABLE void play(const QString &name, qreal volume = 1.0);

private:
    struct Voice {
        const std::vector<float> *pcm;
        size_t pos;
        float gain;
    };
    static void callback(void *self, Uint8 *stream, int len);
    void mix(float *out, int frames);
    bool openDevice();
    void closeIfQuiet();
    const std::vector<float> *sound(const QString &name);

    QHash<QString, std::vector<float>> m_pcm;   // mono float at 48 kHz, loaded on first use
    QHash<QString, qint64> m_lastPlayed;
    std::vector<Voice> m_voices;                // touched by the audio thread: only under SDL_LockAudioDevice
    SDL_AudioDeviceID m_device = 0;
    int m_sdl = 0;                              // 0 not tried, 1 up, -1 no audio
    int m_channels = 2;
    QTimer m_idle;
};
