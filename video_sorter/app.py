from __future__ import annotations

import sys
from pathlib import Path
from typing import List

from PySide6.QtWidgets import QApplication

from . import config, selftest
from .icon import app_icon
from .ui.main_window import MainWindow


_BUTTON_STYLE = """
QPushButton, QToolButton {
    background-color: #232c3b;
    color: #ffffff;
    border: 1px solid #566378;
    border-radius: 7px;
    min-height: 34px;
    padding: 0 8px;
}
QToolButton {
    min-width: 22px;
}
QPushButton:enabled:hover, QToolButton:enabled:hover {
    background-color: #364660;
}
QPushButton:checked, QToolButton:checked,
QPushButton:pressed, QToolButton:pressed {
    background-color: #254e80;
}
QPushButton:focus, QToolButton:focus {
    border-color: #9accff;
}
QPushButton:disabled, QToolButton:disabled {
    background-color: #28303d;
    color: #a5afbf;
    border-color: #414b5b;
}
"""


def main(argv: List[str] = None) -> int:
    argv = list(sys.argv if argv is None else argv)
    app = QApplication(argv)
    app.setApplicationName(config.APP_NAME)
    app.setApplicationDisplayName(config.APP_NAME)
    app.setOrganizationName(config.ORG_NAME)
    app.setWindowIcon(app_icon())
    app.setStyleSheet(_BUTTON_STYLE)

    wants_self_test, report_path = selftest.parse_args(argv)
    if wants_self_test:
        return selftest.run(report_path)

    window = MainWindow()
    window.show()

    initial = [Path(arg) for arg in argv[1:] if Path(arg).exists()]
    if initial:
        window.open_paths(initial)

    return app.exec()


if __name__ == "__main__":
    raise SystemExit(main())
