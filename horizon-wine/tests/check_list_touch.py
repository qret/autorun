"""A tap on a list row picks it; only a tap on the row already picked changes
its value. One touch used to change and save a value at once."""
from pathlib import Path
import re
import sys

SOURCE = Path(__file__).resolve().parents[1] / 'source/launcher_ui.c'


def tap_case(text, function):
    body = text[text.index(function):]
    tap = body[body.index('case UI_TOUCH_TAP:'):]
    return tap[:tap.index('default:') if function.startswith('enum ui_action ui_list_run') else tap.index('UI_ROW_DROPDOWN')]


def check(text):
    for function, row in (('enum ui_action ui_list_run(', r'rows\[index\]'),
                          ('enum ui_action ui_settings_run(', r'row')):
        tap = tap_case(text, function)
        picked = re.search(r'was_selected\s*=\s*(index|in_list)\s*==\s*list->selection', tap)
        moved = tap.find('list->selection = ')
        guard = re.search(row + r'(\.|->)adjustable\s*&&\s*!was_selected\)\s*continue;', tap)
        change = re.search(row + r'(\.|->)adjustable\)\s*return action_result', tap)
        if not picked or moved < 0 or picked.start() > moved:
            return '%s: the row picked before the tap is not remembered' % function
        if not guard:
            return '%s: a tap on another row still changes its value' % function
        if not change or change.start() < guard.start():
            return '%s: the value changes before the guard' % function
    return None


def main():
    text = SOURCE.read_text()
    error = check(text)
    if error:
        print('FAIL', error)
        return 1
    mutants = {
        'no guard in ui_list_run': text.replace('if (rows[index].adjustable && !was_selected) continue;', '', 1),
        'no guard in ui_settings_run': text.replace('if (row->adjustable && !was_selected) continue;', '', 1),
        'remembered after the move': text.replace(
            'int was_selected = index == list->selection;', 'int was_selected;', 1).replace(
            'list->selection = index;\n', 'list->selection = index;\n                was_selected = index == list->selection;\n', 1),
        'guard inverted': text.replace('if (rows[index].adjustable && !was_selected) continue;',
                                       'if (rows[index].adjustable && was_selected) continue;', 1),
    }
    for name, mutant in mutants.items():
        if mutant == text:
            print('FAIL mutant did not apply:', name)
            return 1
        if check(mutant) is None:
            print('FAIL mutant survived:', name)
            return 1
    print('List touch: a tap picks a row, a second tap changes it (%d mutants caught)' % len(mutants))
    return 0


if __name__ == '__main__':
    sys.exit(main())
