/*
 * Copyright (c) ouncebrew
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

// kaiHEN's configuration parser: defaults, sections, comments and values
// that do not parse.
#include <assert.h>
#include <string.h>

#include "../source/config.hpp"

namespace {

KaihenConfig parse(const char* text, KaihenConfigProblems* problems) {
    KaihenConfig config;
    parseKaihenConfig(text, strlen(text), &config, problems);
    return config;
}

void testDefaults() {
    KaihenConfigProblems problems;
    const KaihenConfig config = parse("", &problems);
    assert(config.layeredfs_enabled);
    assert(config.modules_attach);
    assert(config.modules_creport);
    assert(config.hbloader_override_button == KaihenButton_R);
    assert(!config.log_sd);
    assert(!problems.malformed_lines && !problems.invalid_values);
}

void testLogSetting() {
    KaihenConfigProblems problems;
    KaihenConfig config = parse("[log]\nsd = 1\n", &problems);
    assert(config.log_sd);
    assert(!problems.malformed_lines && !problems.invalid_values);

    problems = {};
    config = parse("[log]\nsd = 0\n", &problems);
    assert(!config.log_sd);
    assert(!problems.malformed_lines && !problems.invalid_values);

    problems = {};
    config = parse("[log]\nsd = maybe\n", &problems);
    assert(!config.log_sd && problems.invalid_values == 1);
}

void testSettings() {
    KaihenConfigProblems problems;
    const KaihenConfig config = parse(
        "; kaiHEN\n"
        "[layeredfs]\r\n"
        "enabled = 0 ; mods off for now\n"
        "\n"
        "[hbloader]\n"
        "  override_key=ZR\n"
        "# a comment\n",
        &problems);
    assert(!config.layeredfs_enabled);
    assert(config.hbloader_override_button == KaihenButton_ZR);
    assert(!problems.malformed_lines && !problems.invalid_values);
}

void testSectionsScopeKeys() {
    // A key counts only in its own section.
    KaihenConfigProblems problems;
    const KaihenConfig config = parse(
        "enabled = 0\n"
        "[hbloader]\n"
        "enabled = 0\n"
        "[other]\n"
        "override_key = L\n",
        &problems);
    assert(config.layeredfs_enabled);
    assert(config.hbloader_override_button == KaihenButton_R);
    assert(!problems.invalid_values);
}

void testProblemsKeepDefaults() {
    KaihenConfigProblems problems;
    const KaihenConfig config = parse(
        "[layeredfs]\n"
        "enabled = maybe\n"
        "[hbloader]\n"
        "override_key = !R\n"
        "override_key\n"
        "[unclosed\n"
        "[layeredfs]\n"
        "unknown = 1\n",
        &problems);
    assert(config.layeredfs_enabled);
    assert(config.hbloader_override_button == KaihenButton_R);
    assert(problems.invalid_values == 2 && problems.malformed_lines == 2);
}

void testLastValueWins() {
    KaihenConfigProblems problems;
    const KaihenConfig config = parse(
        "[layeredfs]\nenabled = 0\nenabled = true\n", &problems);
    assert(config.layeredfs_enabled);
}

void testModulesAndGames() {
    KaihenConfigProblems problems;
    KaihenConfig config = parse(
        "[modules]\n"
        "attach = 1\n"
        "creport = 0\n"
        "[game.0400486024dec000]\n"
        "attach = 0\n"
        "[game.0400F2C0115B6001]\n"
        "unknown = 1\n"
        "[game.0400486024dec000]\n"
        "attach = 0\n",
        &problems);
    assert(config.modules_attach && !config.modules_creport &&
           config.game_count == 2);
    assert(config.games[0].program_id == 0x0400486024dec000ull &&
           config.games[0].has_attach && !config.games[0].attach);
    assert(config.games[1].program_id == 0x0400f2c0115b6001ull &&
           !config.games[1].has_attach);
    assert(!problems.invalid_values && !problems.ignored_game_sections);

    // A game section's keys never change the global ones, and a section
    // whose ID does not parse is ignored.
    problems = {};
    config = parse(
        "[game.0400486024dec000]\n"
        "attach = 0\n"
        "[game.12]\n"
        "attach = 0\n"
        "[game.zz00486024dec000]\n"
        "attach = maybe\n",
        &problems);
    assert(config.modules_attach && config.game_count == 1);   // (the default: on)
    assert(problems.ignored_game_sections == 2 && !problems.invalid_values);

    // Sections beyond the limit are ignored.
    char text[KaihenMaxGameSections * 48 + 64];
    size_t length = 0;
    for (size_t index = 0; index <= KaihenMaxGameSections; index++) {
        static const char Digits[] = "0123456789abcdef";
        length += static_cast<size_t>(__builtin_sprintf(text + length,
            "[game.04000000000%c%c000]\nattach = 0\n",
            Digits[(index >> 4) & 0xf], Digits[index & 0xf]));
    }
    problems = {};
    KaihenConfig many;
    parseKaihenConfig(text, length, &many, &problems);
    assert(many.game_count == KaihenMaxGameSections && problems.ignored_game_sections == 1);
}

/// (nx2 fork) [rescue]: both ways off unless asked for.
void testRescue() {
    KaihenConfigProblems problems;
    KaihenConfig config = parse("", &problems);
    assert(!config.rescue_buttons && !config.rescue_file);
    config = parse("[rescue]\nbuttons = 1\nfile = true\n", &problems);
    assert(config.rescue_buttons && config.rescue_file && !problems.invalid_values);
    config = parse("[rescue]\nbuttons = 2\n", &problems);
    assert(!config.rescue_buttons && problems.invalid_values == 1);
}

} // namespace

int main() {
    testRescue();
    testDefaults();
    testSettings();
    testLogSetting();
    testSectionsScopeKeys();
    testProblemsKeepDefaults();
    testLastValueWins();
    testModulesAndGames();
    return 0;
}
