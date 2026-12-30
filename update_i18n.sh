#!/bin/bash
set -eo pipefail

# Feed authored feature labels to gettext with their asset paths.
python3 - <<'PYLABELS' | xgettext --language=C++ -o translations/game.pot -k__ -
import json
from pathlib import Path

for path in sorted(Path("assets/data/features").rglob("*.json")):
    label = json.loads(path.read_text(encoding="utf-8")).get("label")
    if label:
        print(f'#line 1 "{path}"')
        print(f'__({json.dumps(label, ensure_ascii=False)});')
PYLABELS

xgettext --join-existing -k_ -k__ -k_F -o translations/game.pot src/**/**/*.cpp src/**/*.cpp src/**/**/*.hpp src/**/*.hpp

# msginit --input=translations/game.pot --locale=en_EN --output-file=en.po --no-translator
# msginit --input=translations/game.pot --locale=ru_RU --output-file=ru.po --no-translator
# msginit --input=translations/game.pot --locale=ja_JP --output-file=ja.po --no-translator

msgmerge --update translations/en.po translations/game.pot
msgmerge --update translations/ru.po translations/game.pot
msgmerge --update translations/ja.po translations/game.pot