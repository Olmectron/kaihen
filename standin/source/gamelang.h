// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork) The same file as nx2-flow's loader/runtime/gamelang.h, by the same author: a change goes in both.
//
// The languages a game has, and the one it is told the console has.
//
// A console never tells a game of a language the game doesn't have. Its control data (control.nacp) names the ones it has, and the
// system answers GetDesiredLanguage with the console's own when it is one of them, or with the nearest that is. A game started by
// the loader runs as the title it was started over, and the system goes by THAT title's languages: a game with British English
// alone was told "en-US", looked for the files of a language it was never made with, and ended at the first it couldn't do
// without (a tester's log, 2026-12-27).
//
// Nothing here needs the C library or the console: menu/preview/gamelang_test.c runs it on a computer.
#pragma once

#define NX2_LANGUAGES 16
// in the order of the bits of control.nacp's SupportedLanguageFlag
static const char nx2_languages[NX2_LANGUAGES][8] = {"en-US", "en-GB", "ja", "fr",    "de", "es-419", "es",      "it",
                                                     "nl",    "fr-CA", "pt", "ru",    "ko", "zh-Hant", "zh-Hans", "pt-BR"};

static int nx2_language_same(const char *a, const char *b) {
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}
// Which of them a code is; -1: none (a language of a later system's).
static int nx2_language_at(const char *code) {
    if (nx2_language_same(code, "zh-CN")) code = "zh-Hans";  // (the system's older names for the two)
    if (nx2_language_same(code, "zh-TW")) code = "zh-Hant";
    for (int k = 0; k < NX2_LANGUAGES; k++)
        if (nx2_language_same(code, nx2_languages[k])) return k;
    return -1;
}
// The language a game with these ones (SupportedLanguageFlag) is told when the console's is "code". NULL: code itself, because the
// game has it, or because nothing can be said (the game names none, or names or is asked for one not known here).
static const char *nx2_language_for(unsigned supported, const char *code) {
    // The other form of the same language first, then English, and then whatever the game has, in the order of its bits.
    static const signed char other[NX2_LANGUAGES] = {1, 0, -1, 9, -1, 6, 5, -1, -1, 3, 15, -1, -1, 14, 13, 10};
    const int at = nx2_language_at(code);
    if (at < 0 || !(supported & ((1u << NX2_LANGUAGES) - 1)) || supported >> at & 1) return 0;
    if (other[at] >= 0 && supported >> other[at] & 1) return nx2_languages[(int)other[at]];
    for (int k = 0; k < NX2_LANGUAGES; k++)
        if (supported >> k & 1) return nx2_languages[k];
    return 0;
}
