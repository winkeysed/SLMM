#pragma once

// Аудиоплеер на системном MCI: одна сессия на процесс, плавная громкость,
// отложенная пауза и затухание перед концом трека. Про интерфейс класс не знает:
// наружу отдаются состояние, сообщение для строки статуса и классификация ошибок.

#include <filesystem>
#include <functional>
#include <string>

#include "core/log.h"
#include "core/playback.h"
#include "platform/win_files.h"

namespace slmm {

enum class AudioErrorKind { None, MissingFile, UnsupportedFormat, DeviceBusy, Transient, Internal };

struct AudioError {
    AudioErrorKind kind = AudioErrorKind::None;
    int code = 0;
    std::string text;

    bool ok() const { return kind == AudioErrorKind::None; }
};

enum class PlaybackMode { Idle, Playing, Paused, Finished, Failed };

// Длительности плавных переходов громкости, мс. Ноль отключает конкретный фейд.
struct FadeOptions {
    int inMs = 700;    // нарастание при открытии и продолжении
    int outMs = 500;   // затухание перед паузой
    int endMs = 2000;  // затухание в конце трека
};

class AudioPlayer {
public:
    using Clock = std::function<TimePoint()>;

    explicit AudioPlayer(Logger* logger = nullptr, FadeOptions fade = {}, Clock clock = nullptr);
    ~AudioPlayer();

    AudioPlayer(const AudioPlayer&) = delete;
    AudioPlayer& operator=(const AudioPlayer&) = delete;

    // Повторное открытие без close() запрещено: одна MCI-сессия на процесс.
    bool open(const std::filesystem::path& path, AudioError* error = nullptr);
    void close();

    void startDemo(int durationMs = 275000);
    // Вызывается после сна или приостановки ОС: позиция не прыгает вперёд.
    void onResume();

    bool demo() const { return demoMode_; }
    bool isOpen() const { return opened_; }
    int duration() const { return duration_; }
    // Цель, выбранная пользователем: именно она возвращается после паузы и
    // сохраняется в настройках, даже когда звук выключен кнопкой M.
    int volume() const { return userVolume_; }
    // Фактический уровень прямо сейчас: во время фейда отличается от volume().
    int effectiveVolume() const;
    int appliedVolume() const { return appliedVolume_; }
    bool fading() const { return !demoMode_ && !fader_.finished(); }
    bool paused() const;
    PlaybackMode mode();

    // Выключение звука с запоминанием прежней громкости: volume() не меняется,
    // фейдер уходит в ноль, повторное нажатие возвращает запомненный уровень.
    bool muted() const { return muted_; }
    void toggleMute();

    // Повтор одного трека: в конце дорожка начинается заново, фейд конца
    // отрабатывает как обычно.
    bool loop() const { return loop_; }
    void setLoop(bool on);
    void toggleLoop() { setLoop(!loop_); }

    // Ошибка позиции не роняет интерфейс: возвращается последнее известное значение.
    int position(bool* ok = nullptr);

    // Вызывается каждый кадр: двигает фейды и завершает отложенную паузу.
    void tick();

    void togglePause();
    void seek(int milliseconds);
    void changeVolume(int delta);
    // Стартовая громкость из настроек: до открытия она применяется без фейда,
    // во время воспроизведения — коротким переходом.
    void setVolume(int value);

    // Сообщение для строки состояния интерфейса; пустая строка — проблем нет.
    const std::string& message() const { return message_; }
    void clearMessage() { message_.clear(); }

private:
    void setMessage(std::string text);
    bool applyVolume(int value);
    bool pauseNow();
    void beginFadeIn();
    // Куда должна прийти громкость: ноль при выключенном звуке.
    int fadeTarget() const { return muted_ ? 0 : userVolume_; }

    Logger* logger_ = nullptr;
    bool demoMode_ = false;
    bool opened_ = false;
    bool paused_ = false;
    bool muted_ = false;  // звук выключен кнопкой M, userVolume_ запомнен
    bool loop_ = false;   // повтор текущего трека
    int userVolume_ = 650;
    int appliedVolume_ = -1;
    int duration_ = 0;
    int lastPosition_ = 0;
    int failures_ = 0;
    bool pausePending_ = false;  // затухание идёт, пауза будет отправлена по его концу
    bool endFading_ = false;     // затухание из-за конца трека уже запущено
    bool loopRestartPending_ = false;  // перезапуск уже отправлен, ждём позицию у начала
    bool volumeWarned_ = false;
    bool pauseWarned_ = false;
    bool volumeUnsupported_ = false;  // драйвер не умеет setaudio volume (например, waveaudio)
    FadeOptions fade_;
    Fader fader_;
    DemoTimer timer_;
    std::string message_;
};

}  // namespace slmm
