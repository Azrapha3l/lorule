#!/usr/bin/env python3
"""Prepare a game folder from a decrypted ROM without a window: tools/launcher.py --cli."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import launcher  # noqa: E402

if __name__ == "__main__":
    sys.argv = [sys.argv[0], "--cli"] + sys.argv[1:]
    launcher.main()
