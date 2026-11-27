#include "audio/mci_player.h"

#include <mmsystem.h>

#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <string>

#include "core/mp3.h"
#include "core/text.h"

namespace slmm {

namespace {

constexpr wchar_t kAlias[] = L"slmm_track";

MCIERROR sendRaw(const std::wstring& command) {
    return mciSendStringW(command.c_str(), nullptr, 0, nullptr);
}

MCIERROR queryRaw(const std::wstring& command, std::wstring& out) {
    wchar_t buffer[512]{};
    const MCIERROR code = mciSendStringW(command.c_str(), buffer, 512, nullptr);
    if (code == 0) out = buffer;
    return code;
}

std::string mciErrorText(MCIERROR code) {
    wchar_t buffer[256]{};
    if (mciGetErrorStringW(code, buffer, 256)) return wideToUtf8(buffer);
    return "MCI error " + std::to_string(static_cast<int>(code));
}

// Временный сбой устройства и «такой файл не открыть» — разные вещи для пользователя.
AudioErrorKind classify(MCIERROR code) {
#ifdef MCIERR_FILE_NOT_FOUND
    if (code == MCIERR_FILE_NOT_FOUND) return AudioErrorKind::MissingFile;
#endif
#ifdef MCIERR_INVALID_FILE
    if (code == MCIERR_INVALID_FILE) return AudioErrorKind::UnsupportedFormat;
#endif
#ifdef MCIERR_UNSUPPORTED_FUNCTION
    if (code == MCIERR_UNSUPPORTED_FUNCTION) return AudioErrorKind::UnsupportedFormat;
#endif
#ifdef MCIERR_INVALID_DEVICE_NAME
    if (code == MCIERR_INVALID_DEVICE_NAME) return AudioErrorKind::UnsupportedFormat;
#endif
#ifdef MCIERR_CANNOT_LOAD_DRIVER
    if (code == MCIERR_CANNOT_LOAD_DRIVER) return AudioErrorKind::UnsupportedFormat;
#endif
#ifdef MCIERR_DEVICE_OPEN
    if (code == MCIERR_DEVICE_OPEN) return AudioErrorKind::DeviceBusy;
#endif
#ifdef MCIERR_DEVICE_LOCKED
    if (code == MCIERR_DEVICE_LOCKED) return AudioErrorKind::DeviceBusy;
#endif
#ifdef MCIERR_DEVICE_NOT_READY
    if (code == MCIERR_DEVICE_NOT_READY) return AudioErrorKind::Transient;
#endif
#ifdef MCIERR_HARDWARE
    if (code == MCIERR_HARDWARE) return AudioErrorKind::Transient;
#endif
    return AudioErrorKind::Internal;
}

std::wstring lowerExtension(const std::filesystem::path& path) {
    std::wstring extension = path.extension().wstring();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
    return extension;
}

}  // namespace

AudioPlayer::AudioPlayer(Logger* logger, FadeOptions fade, Clock clock)
    : logger_(logger), fade_(fade), fader_(userVolume_, clock), timer_(275000, clock) {}

AudioPlayer::~AudioPlayer() {
    close();
}

bool AudioPlayer::open(const std::filesystem::path& path, AudioError* error) {
    auto fail = [&](AudioErrorKind kind, MCIERROR code, std::string text) {
        if (error) *error = AudioError{kind, static_cast<int>(code), text};
        if (logger_) logger_->error(text);
        setMessage(text);
        return false;
    };

    if (opened_) return fail(AudioErrorKind::Internal, 0, "Устройство уже открыто: сначала close()");
    if (demoMode_) return fail(AudioErrorKind::Internal, 0, "Демо-режим уже запущен");

    std::error_code absoluteError;
    const std::filesystem::path absolute = std::filesystem::absolute(path, absoluteError);
    const std::string display = wideToUtf8((absoluteError ? path : absolute).wstring());

    if (!fileExists(path)) return fail(AudioErrorKind::MissingFile, 0, "Аудиофайл не найден: " + display);

    const std::wstring type = lowerExtension(path) == L".wav" ? L"waveaudio" : L"mpegvideo";
    const std::wstring alias(kAlias);
    std::wstring target = toExtendedPath(path);
    if (target.find(L'"') != std::wstring::npos) {
        return fail(AudioErrorKind::Internal, 0, "Путь к аудио содержит недопустимую кавычку");
    }

    MCIERROR code = sendRaw(L"open \"" + target + L"\" type " + type + L" alias " + alias);
    if (code != 0) {
        // MCI не всегда понимает префикс \\?\ — пробуем 8.3-имя.
        bool shortOk = false;
        const std::wstring shortPath = toShortPath(path, &shortOk);
        if (shortOk && !shortPath.empty() && shortPath != target) {
            code = sendRaw(L"open \"" + shortPath + L"\" type " + type + L" alias " + alias);
        }
    }
    if (code != 0) {
        const AudioErrorKind kind = classify(code);
        const std::string hint = kind == AudioErrorKind::UnsupportedFormat
                                     ? "Формат не поддерживается системным MCI: " + display
                                     : "Не удалось открыть аудио: " + mciErrorText(code);
        return fail(kind, code, hint);
    }

    opened_ = true;
    demoMode_ = false;
    paused_ = false;
    lastPosition_ = 0;
    failures_ = 0;
    loopRestartPending_ = false;
    volumeUnsupported_ = false;
    volumeWarned_ = false;
    pauseWarned_ = false;
    clearMessage();

    auto abort = [&](MCIERROR failure, const std::string& what) {
        close();
        return fail(classify(failure), failure, what + ": " + mciErrorText(failure));
    };

    if ((code = sendRaw(L"set " + alias + L" time format milliseconds")) != 0) {
        return abort(code, "Не удалось задать формат времени");
    }
    std::wstring lengthText;
    if ((code = queryRaw(L"status " + alias + L" length", lengthText)) != 0) {
        return abort(code, "Не удалось получить длительность");
    }
    int mciDuration = 0;
    try {
        mciDuration = std::max(0, std::stoi(lengthText));
    } catch (const std::exception&) {
        mciDuration = 0;
    }
    duration_ = mciDuration;

    // MCI считает длительность VBR-файла по битрейту первого кадра и не смотрит
    // на Xing/Info, поэтому 2-минутный трек легко превращается в 9-минутный.
    // Для MP3 берём точное значение из самого файла, а MCI остаётся запасным
    // вариантом: файл может быть больше лимита readFile или нестандартным.
    if (type == L"mpegvideo") {
        std::string bytes;
        if (readFile(path, bytes)) {
            const int parsed = mp3DurationMs(bytes);
            if (parsed > 0) {
                if (logger_ && (parsed - mciDuration > 1000 || mciDuration - parsed > 1000)) {
                    logger_->info("длительность MP3 из заголовка: " + formatTime(parsed) + ", MCI: " +
                                  formatTime(mciDuration));
                }
                duration_ = parsed;
            }
        }
    }

    // Старт с нуля: громкость поднимается плавно, а не прыгает.
    applyVolume(0);
    if ((code = sendRaw(L"play " + alias)) != 0) {
        return abort(code, "Не удалось начать воспроизведение");
    }
    beginFadeIn();

    if (logger_) logger_->info("открыт трек: " + display);
    return true;
}

void AudioPlayer::close() {
    if (!opened_) return;
    const std::wstring alias(kAlias);
    sendRaw(L"stop " + alias);
    sendRaw(L"close " + alias);
    opened_ = false;
    paused_ = false;
    pausePending_ = false;
    endFading_ = false;
    loopRestartPending_ = false;
    appliedVolume_ = -1;
    volumeUnsupported_ = false;
    lastPosition_ = 0;
    failures_ = 0;
    fader_.jump(0);
    if (logger_) logger_->info("MCI-устройство закрыто");
}

void AudioPlayer::startDemo(int durationMs) {
    if (opened_) close();
    demoMode_ = true;
    paused_ = false;
    pausePending_ = false;
    endFading_ = false;
    loopRestartPending_ = false;
    duration_ = std::max(1, durationMs);
    lastPosition_ = 0;
    fader_.jump(fadeTarget());
    timer_ = DemoTimer(duration_, nullptr);
    timer_.start();
}

void AudioPlayer::onResume() {
    if (demoMode_) {
        timer_.rebase();
        if (logger_) logger_->info("демо-таймер пересинхронизирован после паузы системы");
        return;
    }
    if (opened_) position(nullptr);
}

bool AudioPlayer::paused() const {
    return demoMode_ ? timer_.paused() : paused_;
}

int AudioPlayer::position(bool* ok) {
    if (ok) *ok = true;
    if (demoMode_) return timer_.position();
    if (!opened_) return lastPosition_;

    std::wstring text;
    const std::wstring alias(kAlias);
    const MCIERROR code = queryRaw(L"status " + alias + L" position", text);
    if (code != 0) {
        ++failures_;
        if (logger_ && (failures_ == 1 || failures_ % 120 == 0)) {
            logger_->warning("позиция MCI недоступна: " + mciErrorText(code));
        }
        if (failures_ >= 5) setMessage("Позиция аудио недоступна, плеер продолжает работу");
        if (ok) *ok = false;
        return lastPosition_;
    }

    failures_ = 0;
    int value = lastPosition_;
    try {
        value = std::stoi(text);
    } catch (const std::exception&) {
        value = lastPosition_;
    }
    value = std::max(0, value);
    if (duration_ > 0) value = std::min(value, duration_);
    lastPosition_ = value;
    return value;
}

PlaybackMode AudioPlayer::mode() {
    if (demoMode_) {
        if (timer_.finished()) return PlaybackMode::Finished;
        return timer_.paused() ? PlaybackMode::Paused : PlaybackMode::Playing;
    }
    if (!opened_) return PlaybackMode::Idle;
    if (duration_ > 0 && position() >= duration_ - 30) return PlaybackMode::Finished;
    return paused_ ? PlaybackMode::Paused : PlaybackMode::Playing;
}

bool AudioPlayer::pauseNow() {
    const MCIERROR code = sendRaw(L"pause " + std::wstring(kAlias));
    if (code != 0) {
        if (logger_ && !pauseWarned_) {
            pauseWarned_ = true;
            logger_->warning("пауза MCI: " + mciErrorText(code));
        }
        setMessage("Не удалось поставить паузу: " + mciErrorText(code));
        return false;
    }
    pauseWarned_ = false;
    paused_ = true;
    pausePending_ = false;
    return true;
}

int AudioPlayer::effectiveVolume() const {
    if (demoMode_) return muted_ ? 0 : userVolume_;
    return fader_.value();
}

bool AudioPlayer::applyVolume(int value) {
    if (volumeUnsupported_) return false;
    value = Fader::clampValue(value);
    const MCIERROR code =
        sendRaw(L"setaudio " + std::wstring(kAlias) + L" volume to " + std::to_wstring(value));
    if (code != 0) {
        // waveaudio в Windows не знает команду setaudio volume: дальше дёргать бессмысленно.
        if (code == MCIERR_UNRECOGNIZED_COMMAND || code == MCIERR_UNSUPPORTED_FUNCTION) {
            volumeUnsupported_ = true;
        }
        if (logger_ && !volumeWarned_) {
            volumeWarned_ = true;
            logger_->warning("громкость MCI: " + mciErrorText(code));
            setMessage("Устройство не поддерживает регулировку громкости");
        }
        return false;
    }
    appliedVolume_ = value;
    return true;
}

void AudioPlayer::beginFadeIn() {
    applyVolume(0);
    fader_.jump(0);
    fader_.rampTo(fadeTarget(), fade_.inMs);
}

void AudioPlayer::toggleMute() {
    muted_ = !muted_;
    if (logger_) logger_->info(muted_ ? "звук выключен" : "звук включён");

    // До открытия трека фейдеру достаточно прыгнуть: нарастание начнётся с нуля.
    if (!opened_) {
        fader_.jump(fadeTarget());
        return;
    }
    // Тишина ставится и снимается коротким переходом, без щелчков.
    if (!paused_ && !pausePending_ && !endFading_) fader_.rampTo(fadeTarget(), 120);
}

void AudioPlayer::setLoop(bool on) {
    if (loop_ == on) return;
    loop_ = on;
    loopRestartPending_ = false;
    if (logger_) logger_->info(on ? "повтор трека включён" : "повтор трека выключен");
}

void AudioPlayer::tick() {
    if (demoMode_) {
        if (loop_ && timer_.finished()) timer_.seek(0);
        return;
    }
    if (!opened_) return;

    const int current = position();

    // Затухание в конце трека: стартует один раз, когда до конца остаётся endMs.
    if (!paused_ && !pausePending_ && !endFading_ && duration_ > 0) {
        const int remaining = duration_ - current;
        if (remaining > 0 && remaining <= fade_.endMs) {
            endFading_ = true;
            fader_.rampTo(0, remaining);
        }
    }

    const int desired = fader_.value();
    if (!volumeUnsupported_ && desired != appliedVolume_) applyVolume(desired);

    if (pausePending_ && fader_.finished()) pauseNow();

    // Повтор: перезапуск отправляется один раз, дальше ждём позицию у начала,
    // иначе неудачная перемотка повторялась бы каждый кадр и засоряла журнал.
    if (loop_ && duration_ > 0) {
        const bool finished = current >= duration_ - 30;
        if (finished && !pausePending_ && !loopRestartPending_) {
            loopRestartPending_ = true;
            seek(0);
        } else if (!finished) {
            loopRestartPending_ = false;
        }
    }
}

void AudioPlayer::togglePause() {
    if (mode() == PlaybackMode::Finished) {
        seek(0);
        return;
    }
    if (demoMode_) {
        timer_.togglePause();
        return;
    }
    if (!opened_) return;

    const std::wstring alias(kAlias);

    // Повторное нажатие во время затухания отменяет паузу.
    if (pausePending_) {
        pausePending_ = false;
        fader_.rampTo(fadeTarget(), std::max(1, fade_.inMs / 2));
        return;
    }

    if (paused_) {
        const MCIERROR code = sendRaw(L"resume " + alias);
        if (code != 0) {
            if (logger_) logger_->warning("пауза MCI: " + mciErrorText(code));
            setMessage("Не удалось переключить паузу: " + mciErrorText(code));
            return;
        }
        paused_ = false;
        endFading_ = false;
        beginFadeIn();
        return;
    }

    if (fade_.outMs <= 0) {
        fader_.jump(0);
        applyVolume(0);
        pauseNow();
        return;
    }

    // Затухание перед паузой; сам pause отправляется из tick().
    pausePending_ = true;
    fader_.rampTo(0, fade_.outMs);
}

void AudioPlayer::seek(int milliseconds) {
    if (demoMode_) {
        timer_.seek(std::clamp(milliseconds, 0, duration_));
        return;
    }
    if (!opened_) return;

    const std::wstring alias(kAlias);
    int target = std::clamp(milliseconds, 0, duration_ > 0 ? duration_ - 1 : 0);
    MCIERROR code = sendRaw(L"play " + alias + L" from " + std::to_wstring(target));
    // play from всегда снимает паузу, поэтому состояние восстанавливается отдельно.
    if (code == 0 && paused_) code = sendRaw(L"pause " + alias);
    if (code != 0) {
        if (logger_) logger_->warning("перемотка MCI: " + mciErrorText(code));
        setMessage("Перемотка не удалась: " + mciErrorText(code));
        return;
    }
    lastPosition_ = target;
    // Перемотка отменяет отложенную паузу и затухание конца трека.
    pausePending_ = false;
    endFading_ = false;
    if (!paused_) fader_.rampTo(fadeTarget(), 150);
}

void AudioPlayer::changeVolume(int delta) {
    userVolume_ = Fader::clampValue(userVolume_ + delta);
    if (demoMode_ || !opened_) return;
    // Во время затухания цель не трогаем: трек всё равно уходит в паузу или кончается.
    if (!paused_ && !pausePending_ && !endFading_) fader_.rampTo(fadeTarget(), 120);
}

void AudioPlayer::setVolume(int value) {
    userVolume_ = Fader::clampValue(value);
    if (!opened_) {
        // До open(): фейдер уже должен показывать стартовое значение, иначе
        // beginFadeIn() начнёт нарастание не с той громкости.
        fader_.jump(fadeTarget());
        return;
    }
    if (!paused_ && !pausePending_ && !endFading_) fader_.rampTo(fadeTarget(), 120);
}

void AudioPlayer::setMessage(std::string text) {
    message_ = std::move(text);
}

}  // namespace slmm
