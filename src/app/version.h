#pragma once

// Издатель, версия и ссылка на репозиторий в одном месте: их читают ресурс
// версии (`slmm.rc`, его обрабатывает тот же препроцессор) и справка в консоли.
// Только макросы — файл должен собираться и `windres`, и компилятором C++.

#define SLMM_PUBLISHER      "winkeysed"
#define SLMM_PRODUCT        "SLMM"
#define SLMM_DESCRIPTION    "SLMM terminal player"
#define SLMM_COPYRIGHT      "Copyright (C) 2026 winkeysed"
#define SLMM_REPOSITORY     "https://github.com/winkeysed/SLMM"

#define SLMM_VERSION_TEXT   "1.0.0.0"
#define SLMM_FILE_VERSION   1, 0, 0, 0
#define SLMM_PRODUCT_VERSION 1, 0, 0, 0
