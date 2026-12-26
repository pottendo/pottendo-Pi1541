#!/usr/bin/env python3

from pathlib import Path


ROOT = Path(__file__).resolve().parent.parent
README = ROOT / "README.md"
INCLUDE = ROOT / "src" / "webcontent" / "credits-content.html"
BEGIN = "<!-- BEGIN INCLUDE: src/webcontent/credits-content.html -->"
END = "<!-- END INCLUDE: src/webcontent/credits-content.html -->"
README_LOGO_PATH = 'src="src/webcontent/pi1541-logo.png"'
WEB_LOGO_PATH = 'src="/pi1541-logo.png"'


def main() -> None:
    readme = README.read_text(encoding="utf-8")
    begin = readme.index(BEGIN) + len(BEGIN)
    end = readme.index(END, begin)
    content = INCLUDE.read_text(encoding="utf-8").rstrip()
    content = content.replace(WEB_LOGO_PATH, README_LOGO_PATH)
    updated = f"{readme[:begin]}\n{content}\n{readme[end:]}"
    README.write_text(updated, encoding="utf-8")


if __name__ == "__main__":
    main()
